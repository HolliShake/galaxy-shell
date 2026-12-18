/*
 * galaxy-sni-menu.c — the native-GTK DBusMenu popover (Tools/).
 *
 * The delegate the shell spawns (Applets/sni_gtk.c) when a tray item
 * built on libdbusmenu/libappindicator (pasystray, nm-applet, Chromium,
 * ...) is clicked: those apps do not draw their menus, they publish a
 * com.canonical.dbusmenu object and expect the tray host to render it.
 * GalaxyShell can draw it itself (Applets/sni_menu.c, the Gruvbox
 * canvas) — but a GTK app's menu only looks right in that GTK theme,
 * so when this helper is available the menu is handed over here and
 * shown as a real GtkMenu: fonts, checkmarks, radio groups, hover
 * states and icon sizes all come from the active GTK theme, which is
 * exactly what those applets would show themselves.
 *
 * Built only when pkg-config finds gtk+-3.0 (the shell never links
 * GTK); installed as galaxy-sni-menu next to the galaxy binary.
 *
 * usage: galaxy-sni-menu <bus name> <object path> <x> <y> <button> <time>
 *
 *   <bus name>    the StatusNotifierItem's bus name (hosts the menu)
 *   <object path> the com.canonical.dbusmenu object path
 *   <x> <y>       root-window position to pop up at (the click)
 *   <button>      the triggering mouse button (1 or 3)
 *   <time>        the triggering X server timestamp
 *
 * Protocol (the subset a tray menu needs):
 *   - AboutToShow(0) is asked first; some clients only build their
 *     layout once asked.  Failure changes nothing — GetLayout follows.
 *   - GetLayout(0, 4, []) returns (u revision, v (ia{sv}av)): the page
 *     tree; every node is {int32 id, a{sv} properties, av children}.
 *     The properties honored here: label, enabled, visible, type
 *     ("separator"), children-display ("submenu"), icon-name,
 *     toggle-type ("check" / "radio") and toggle-state.
 *   - Event(id, "clicked", int32 0, timestamp) activates a row;
 *     "opened"/"closed" are sent for every page that goes on/off
 *     screen so the client can lazily build submenus.
 *
 * Exits when the menu is dismissed (selection-done), or after 60 s as
 * a safety net so no helper can outlive its menu.
 *
 * Readiness (fd 3): the spawning shell dup2s a pipe onto fd 3 before
 * exec and waits briefly for "R", written once the menu maps. The shell
 * separately captures stderr so startup failures remain visible even
 * when they occur before this program enters main().
 */
#include <gtk/gtk.h>
#include <gdk/gdkx.h>
#include <X11/Xlib.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MENU_IFACE "com.canonical.dbusmenu"

/* the one connection + target, threaded through the build callbacks */
static GDBusConnection *g_bus;
static const char *g_name, *g_path;

static void startup_error(const char *program, const char *reason)
{
    fprintf(stderr, "%s: %s\n", program, reason);
}

/* ------------------------------------------------------------------ */
/* DBusMenu calls                                                      */
/* ------------------------------------------------------------------ */

/*
 * send_event() — Event(id, <event>, int32 0, timestamp).  Fire and
 * forget: a menu host does not wait for the item to react.
 */
static void send_event(gint32 id, const char *event, guint32 timestamp)
{
    g_dbus_connection_call(
        g_bus, g_name, g_path, MENU_IFACE, "Event",
        g_variant_new("(isvu)", id, event, g_variant_new_int32(0),
                      timestamp),
        NULL, G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL, NULL);
}

/*
 * ask_about_to_show() — AboutToShow(<parent>): the hint clients need
 * before they can build that page.  Its failure is tolerated.
 */
static void ask_about_to_show(gint32 parent)
{
    g_dbus_connection_call(
        g_bus, g_name, g_path, MENU_IFACE, "AboutToShow",
        g_variant_new("(i)", parent),
        NULL, G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL, NULL);
}

/* ------------------------------------------------------------------ */
/* Layout -> GtkMenu                                                   */
/* ------------------------------------------------------------------ */

/*
 * prop_value() — the value of <key> in the node's a{sv}, in whatever
 * shape the client shipped it: proper DBusMenu (and libdbusmenu, what
 * pasystray/nm-applet use) wraps every value in a VARIANT; some
 * hand-rolled clients (our sni-menu-test among them) store it bare.
 * Both are accepted; the caller owns the returned reference.
 */
static GVariant *prop_value(GVariant *props, const char *key,
                            const GVariantType *type)
{
    GVariant *boxed = g_variant_lookup_value(props, key, NULL);
    if (!boxed)
        return NULL;
    if (g_variant_is_of_type(boxed, G_VARIANT_TYPE_VARIANT)) {
        GVariant *inner = g_variant_get_variant(boxed);
        g_variant_unref(boxed);
        if (!g_variant_is_of_type(inner, type)) {
            g_variant_unref(inner);
            return NULL;
        }
        return inner;
    }
    if (!g_variant_is_of_type(boxed, type)) {
        g_variant_unref(boxed);
        return NULL;
    }
    return boxed;
}

/* string reader with a caller buffer; false when the key is absent. */
static bool prop_string(GVariant *props, const char *key,
                        char *out, size_t cap)
{
    out[0] = '\0';
    GVariant *value = prop_value(props, key, G_VARIANT_TYPE_STRING);
    if (value) {
        snprintf(out, cap, "%s", g_variant_get_string(value, NULL));
        g_variant_unref(value);
    }
    return out[0] != '\0';
}

static gboolean prop_bool(GVariant *props, const char *key, gboolean def)
{
    gboolean value = def;
    GVariant *boxed = prop_value(props, key, G_VARIANT_TYPE_BOOLEAN);
    if (boxed) {
        value = g_variant_get_boolean(boxed);
        g_variant_unref(boxed);
    }
    return value;
}

static gint32 prop_int(GVariant *props, const char *key, gint32 def)
{
    gint32 value = def;
    GVariant *boxed = prop_value(props, key, G_VARIANT_TYPE_INT32);
    if (boxed) {
        value = g_variant_get_int32(boxed);
        g_variant_unref(boxed);
    }
    return value;
}

/* row activation -> "clicked" (the id rides on the widget) */
static void on_activate(GtkWidget *item)
{
    gint32 id = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(item),
                                                  "dbus-id"));
    if (id > 0)
        send_event(id, "clicked", gtk_get_current_event_time());
}

/* submenu pages going on/off screen -> "opened" / "closed" for the row
 * whose page it is (the parent id rides on the submenu) */
static void on_page_shown(GtkWidget *page)
{
    gint32 parent = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(page),
                                                     "dbus-parent-id"));
    send_event(parent, "opened", gtk_get_current_event_time());
}

static void on_page_hidden(GtkWidget *page)
{
    gint32 parent = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(page),
                                                     "dbus-parent-id"));
    send_event(parent, "closed", gtk_get_current_event_time());
}

/*
 * build_page() — turn the <children> ("av") of a layout node into menu
 * items of <menu>.  <radio_group> carries the page's radio anchor so
 * sibling radio rows share one group, exactly like in the GTK apps.
 */
static void build_page(GtkWidget *menu, GVariant *children)
{
    GtkRadioMenuItem *radio_anchor = NULL;

    GVariantIter iter;
    GVariant *child;
    g_variant_iter_init(&iter, children);
    while ((child = g_variant_iter_next_value(&iter))) {
        /* children are variants wrapping (ia{sv}av); a few clients
         * (our test one among them) ship the struct bare — accept both,
         * exactly as the shell's own sni_menu.c does. */
        GVariant *node;
        if (g_variant_is_of_type(child, G_VARIANT_TYPE_VARIANT))
            node = g_variant_get_variant(child);
        else
            node = g_variant_ref(child);
        if (!g_variant_is_of_type(node, G_VARIANT_TYPE("(ia{sv}av)"))) {
            g_variant_unref(node);
            g_variant_unref(child);
            continue;
        }
        gint32 id = 0;
        GVariant *props = NULL, *kids = NULL;
        g_variant_get(node, "(i@a{sv}@av)", &id, &props, &kids);

        char type[16], label[128], toggle[16], icon[96];
        bool has_type = prop_string(props, "type", type, sizeof type);
        bool has_label = prop_string(props, "label", label, sizeof label);
        bool has_toggle = prop_string(props, "toggle-type", toggle,
                                       sizeof toggle);
        bool has_icon = prop_string(props, "icon-name", icon, sizeof icon);
        GtkWidget *item;

        if (has_type && strcmp(type, "separator") == 0) {
            item = gtk_separator_menu_item_new();
        } else if (has_toggle && strcmp(toggle, "check") == 0) {
            item = gtk_check_menu_item_new_with_label(
                    has_label ? label : "");
            gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(item),
                                           prop_int(props, "toggle-state",
                                                    0) >= 1);
        } else if (has_toggle && strcmp(toggle, "radio") == 0) {
            GSList *group = radio_anchor
                ? gtk_radio_menu_item_get_group(radio_anchor) : NULL;
            item = gtk_radio_menu_item_new_with_label(group,
                                                      has_label ? label : "");
            if (!radio_anchor)
                radio_anchor = GTK_RADIO_MENU_ITEM(item);
            gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(item),
                                           prop_int(props, "toggle-state",
                                                    0) == 1);
        } else if (has_label) {
            /* an icon row becomes image + label in a box: GTK3 has no
             * gtk_menu_item_set_image, and the box is exactly what the
             * GTK apps' menus look like (themed spacing, themed icon) */
            if (has_icon) {
                item = gtk_menu_item_new();
                GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
                gtk_box_pack_start(GTK_BOX(box),
                                   gtk_image_new_from_icon_name(
                                       icon, GTK_ICON_SIZE_MENU),
                                   FALSE, FALSE, 0);
                gtk_box_pack_start(GTK_BOX(box), gtk_label_new(label),
                                   FALSE, FALSE, 0);
                gtk_container_add(GTK_CONTAINER(item), box);
                gtk_widget_show_all(item);
            } else {
                item = gtk_menu_item_new_with_label(label);
            }
        } else if (has_icon) {
            /* an icon row with no label: the icon alone in the box */
            item = gtk_menu_item_new();
            GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
            gtk_box_pack_start(GTK_BOX(box),
                               gtk_image_new_from_icon_name(
                                   icon, GTK_ICON_SIZE_MENU),
                               FALSE, FALSE, 0);
            gtk_container_add(GTK_CONTAINER(item), box);
            gtk_widget_show_all(item);
        } else {
            /* neither label nor icon: drop the row, as hosts do */
            g_variant_unref(kids);
            g_variant_unref(props);
            g_variant_unref(node);
            g_variant_unref(child);
            continue;
        }

        g_object_set_data(G_OBJECT(item), "dbus-id",
                          GINT_TO_POINTER(id));
        if (!prop_bool(props, "enabled", TRUE))
            gtk_widget_set_sensitive(item, FALSE);
        g_signal_connect(item, "activate", G_CALLBACK(on_activate), NULL);
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
        /* GTK3 does not realize menu items implicitly: a row that was
         * never shown leaves a hole, and a page of them collapses to a
         * few pixels of empty padding.  Hidden-on-purpose rows keep
         * their invisibility after the generic show. */
        gtk_widget_show_all(item);
        if (!prop_bool(props, "visible", TRUE))
            gtk_widget_set_visible(item, FALSE);

        /* the row opens a sub page: fetch-less recursion — GetLayout
         * returned the whole tree, so the page is already in <kids> */
        char display[24];
        if (prop_string(props, "children-display", display,
                        sizeof display) &&
                strcmp(display, "submenu") == 0 &&
                g_variant_n_children(kids) > 0) {
            GtkWidget *sub = gtk_menu_new();
            g_object_set_data(G_OBJECT(sub), "dbus-parent-id",
                              GINT_TO_POINTER(id));
            g_signal_connect(sub, "show", G_CALLBACK(on_page_shown),
                             NULL);
            g_signal_connect(sub, "hide", G_CALLBACK(on_page_hidden),
                             NULL);
            build_page(sub, kids);
            gtk_menu_item_set_submenu(GTK_MENU_ITEM(item), sub);
        }

        g_variant_unref(kids);
        g_variant_unref(props);
        g_variant_unref(node);
        g_variant_unref(child);
    }
}

/* ------------------------------------------------------------------ */
/* Popup                                                               */
/* ------------------------------------------------------------------ */

typedef struct { int x, y; } PopupPos;

/* position the menu at the click — what the shell passed on the argv */
static void position_menu(GtkMenu *menu, gint *x, gint *y,
                          gboolean *push_in, gpointer user)
{
    PopupPos *pos = user;
    *x = pos->x;
    *y = pos->y;
    *push_in = FALSE;      /* slide off-screen edges back on, as menus do */
    (void)menu;
}

/*
 * claim_menu_selection() — take over the _GALAXY_SNI_MENU_S<n>
 * selection on the menu's own window.  The spawning shell claimed it
 * on its tray host when it forked us (the deterministic double-spawn
 * guard: a click while the selection is owned spawns nothing); the
 * transfer onto OUR window makes the ownership live exactly as long
 * as this menu does — the X server releases it when we exit, so the
 * moment the user dismisses the menu the slot is free again.  The
 * shell also uses the ownership to tell protocol-aware helpers from
 * old ones: it releases the slot itself if we never claimed it.
 */
static void claim_menu_selection(GtkWidget *menu)
{
    Display *xd = gdk_x11_get_default_xdisplay();
    if (!xd)
        return;
    GdkWindow *win = gtk_widget_get_window(menu);
    if (!win)
        return;
    char name[64];
    snprintf(name, sizeof name, "_GALAXY_SNI_MENU_S%d",
             DefaultScreen(xd));
    Atom atom = XInternAtom(xd, name, False);
    XSetSelectionOwner(xd, atom, gdk_x11_window_get_xid(win),
                       CurrentTime);
    XFlush(xd);
}

/*
 * announce_ready() — "R" on fd 3 once the menu is MAPPED: the
 * spawning shell (Applets/sni_gtk.c) waits for exactly this byte, and
 * falls back to drawing its own menu when it never comes (crash, no
 * bus, no display, empty layout).  fd 3 is the readiness pipe the
 * shell dup2'd before exec; nothing else sits there.  The selection
 * claim happens FIRST (see above), then the byte — write it late —
 * after gtk_menu_popup and the first map — so "ready" really means
 * "a menu is on screen the user can see, and we own its slot".
 */
static gboolean announce_ready(gpointer user)
{
    GtkWidget *menu = user ? GTK_WIDGET(user) : NULL;
    if (menu)
        claim_menu_selection(menu);
    int devnull = open("/dev/null", O_WRONLY);
    if (devnull >= 0) {
        dup2(devnull, STDERR_FILENO);
        if (devnull != STDERR_FILENO)
            close(devnull);
    }
    ssize_t ignored = write(3, "R", 1);
    (void)ignored;                          /* the shell may be gone: fine */
    return FALSE;                           /* one-shot */
}

/* the menu is gone (something was picked or dismissed): time to exit */
static void on_selection_done(GtkMenuShell *menu)
{
    send_event(0, "closed", gtk_get_current_event_time());
    gtk_main_quit();
    (void)menu;
}

/*
 * on_menu_unmapped() — the dismissal backstop.  A menu unmapping is
 * the one signal every dismissal path produces; selection-done is the
 * polite one, but the activating-release race could unmap the menu
 * without it (a helper that stayed alive held its bus connections and
 * X resources for the full safety-net minute).  Give the regular path
 * a short grace to run first, then quit if the menu really is down.
 */
static gboolean quit_if_unmapped(gpointer user)
{
    GtkWidget *menu = user;
    if (!gtk_widget_get_mapped(menu))
        gtk_main_quit();
    else
        g_timeout_add(200, quit_if_unmapped, menu);   /* remapped: watch again */
    return FALSE;
}

static void on_menu_unmapped(GtkWidget *menu)
{
    g_timeout_add(200, quit_if_unmapped, menu);
}

/* safety net: no popover may outlive its menu by minutes */
static gboolean timeout_quit(gpointer user)
{
    gtk_main_quit();
    return FALSE;
}

int main(int argc, char **argv)
{
    /* --warmup: the shell spawns us once at startup so the FIRST real
     * menu does not pay GTK's cold start (fontconfig cache
     * generation, the theme parse) inside the shell's readiness
     * window.  Initialize GTK, touch the CSS/font machinery, exit. */
    if (argc == 2 && strcmp(argv[1], "--warmup") == 0) {
        gtk_init(&argc, &argv);
        GtkWidget *label = gtk_label_new("warmup");
        GtkWidget *menu = gtk_menu_new();
        (void)label; (void)menu;        /* their creation warms Pango +
                                         * the CSS provider; nothing maps */
        g_object_unref(menu);
        g_object_unref(label);
        return 0;
    }

    if (argc != 7 || !*argv[1] || !*argv[2]) {
        startup_error(argv[0], "invalid helper arguments");
        return 2;
    }
    PopupPos pos = { atoi(argv[3]), atoi(argv[4]) };
    guint button = (guint)strtoul(argv[5], NULL, 10);
    guint32 time = (guint32)strtoul(argv[6], NULL, 10);

    if (!gtk_init_check(&argc, &argv)) {
        startup_error(argv[0], "could not connect to the X display");
        return 1;
    }

    GError *error = NULL;
    g_bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, &error);
    if (!g_bus) {
        char reason[220];
        snprintf(reason, sizeof reason, "no session bus: %s",
                 error ? error->message : "?");
        startup_error(argv[0], reason);
        g_clear_error(&error);
        return 1;
    }
    g_name = argv[1];
    g_path = argv[2];

    ask_about_to_show(0);

    /* GetLayout(parent=0, depth=4, no property filter) */
    GVariant *reply = g_dbus_connection_call_sync(
        g_bus, g_name, g_path, MENU_IFACE, "GetLayout",
        g_variant_new("(ii@as)", (gint32)0, (gint32)4,
                      g_variant_new_strv(NULL, 0)),
        NULL, G_DBUS_CALL_FLAGS_NONE, 5000, NULL,
        &error);
    if (!reply) {
        char reason[220];
        snprintf(reason, sizeof reason, "GetLayout failed: %s",
                 error ? error->message : "?");
        startup_error(argv[0], reason);
        g_error_free(error);
        return 1;
    }

    /*
     * The reply is (u v) with the layout node wrapped in a variant, but
     * some StatusNotifier implementations (our test client among them)
     * sign it (u (ia{sv}av)) with the node bare.  Read the children
     * positionally and unwrap whatever shape came: both are accepted,
     * exactly as the shell's own sni_menu.c does.
     */
    GVariant *node = g_variant_get_child_value(reply, 1);
    if (g_variant_is_of_type(node, G_VARIANT_TYPE_VARIANT)) {
        GVariant *outer = node;                     /* the wrapper's ref */
        node = g_variant_get_variant(outer);        /* the node, new ref */
        g_variant_unref(outer);
    }
    if (!g_variant_is_of_type(node, G_VARIANT_TYPE("(ia{sv}av)"))) {
        char reason[220];
        snprintf(reason, sizeof reason, "unexpected GetLayout payload: %s",
                 g_variant_get_type_string(node));
        startup_error(argv[0], reason);
        g_variant_unref(node);
        g_variant_unref(reply);
        return 1;
    }
    gint32 root_id = 0;
    GVariant *props = NULL, *children = NULL;
    g_variant_get(node, "(i@a{sv}@av)", &root_id, &props, &children);

    GtkWidget *menu = gtk_menu_new();

    /*
     * No black popover: a GtkMenu wants the screen's RGBA visual (the
     * theme rounds its corners), but an RGBA window that nobody
     * composites shows its transparent pixels as BLACK.  So the visual
     * is chosen explicitly: RGBA only when a compositing manager owns
     * the CM selection (gdk_screen_is_composited), the plain system
     * visual otherwise — opaque corners beat black ones.  Under
     * GalaxyShell's own compositor the RGBA menu is redirected and
     * blended like every other override-redirect window, so the theme's
     * translucency survives there.
     */
    {
        GdkScreen *screen = gdk_screen_get_default();
        GdkVisual *visual = gdk_screen_is_composited(screen)
                ? gdk_screen_get_rgba_visual(screen) : NULL;
        if (!visual)
            visual = gdk_screen_get_system_visual(screen);
        if (visual)
            gtk_widget_set_visual(menu, visual);
    }

    build_page(menu, children);
    g_variant_unref(children);
    g_variant_unref(props);
    g_variant_unref(node);
    g_variant_unref(reply);
    GList *items = gtk_container_get_children(GTK_CONTAINER(menu));
    if (!items) {
        startup_error(argv[0], "the item published an empty menu");
        gtk_widget_destroy(menu);
        return 1;
    }
    g_list_free(items);

    gtk_menu_set_screen(GTK_MENU(menu),
                        gdk_screen_get_default());
    g_signal_connect(menu, "selection-done",
                     G_CALLBACK(on_selection_done), NULL);
    /* a dismissed menu must not leave a zombie helper behind: the
     * activating-release race below can unmap the menu through a path
     * that never reaches selection-done, and a helper that stays alive
     * holds its DBusMenu connections and X resources until the 60 s
     * safety net.  The menu itself unmapping is the reliable signal. */
    g_signal_connect(menu, "unmap",
                     G_CALLBACK(on_menu_unmapped), NULL);
    g_timeout_add(60000, timeout_quit, NULL);          /* the safety net */

    send_event(0, "opened", time);
    /* THE ACTIVATING-RELEASE RACE — fixed on the shell side (see
     * Applets/sni.c): the shell now opens this helper on the RELEASE
     * of the click, never on the press, so by the time this process
     * starts the initiating button is already up — no pending release
     * can ever land on the freshly grabbed menu and dismiss it (the
     * "clicking the tray icon does nothing" report on real hardware;
     * synthesized test clicks that never released the button could
     * not reproduce it).  Popping with the REAL <button> is therefore
     * safe again and gives the native GTK menu semantics: press an
     * item, drag, release to select. */
    gtk_menu_popup(GTK_MENU(menu), NULL, NULL, position_menu, &pos,
                   button, time);
    /* readiness: the claim then the byte go out once the menu is
     * actually mapped — an idle callback fires after the popup's
     * first map/expose cycle, which is the first moment the popover
     * is really on screen */
    g_idle_add(announce_ready, menu);
    gtk_main();
    return 0;
}
