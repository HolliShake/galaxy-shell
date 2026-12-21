# PKGBUILD — GalaxyShell (Arch Linux and derivatives).
#
# Builds from a release tarball or a git checkout (swap source= lines).
# The theme assets (gruvbox cursors/icons, GTK theme) are git submodules
# in a git build and bundled in a release tarball; the Makefile fetches
# them on demand when missing.

pkgname=galaxyshell
pkgver=1.1.0
pkgrel=1
pkgdesc='A Material, galaxy-themed Wayland desktop shell in C23 (wlroots compositor)'
arch=('x86_64' 'aarch64')
url='https://github.com/galaxyshell/galaxyshell'
license=('MIT')
depends=(wlroots-0.18 cairo pango dbus libxkbcommon libinput
         libpulse0 libpng wayland)
makedepends=(git wayland-protocols wlroots-0.18 cairo pango dbus
             libxkbcommon libinput libpulse0 libpng wayland)
optdepends=('polkit-gnome: authentication agent for privileged actions'
            'nm-connection-editor: network settings UI'
            'blueman: Bluetooth device manager'
            'pipewire-pulse: audio on the libpulse path'
            'gtk3: native GTK tray menus (galaxy-sni-menu)')
source=("$pkgname-$pkgver.tar.gz")
sha256sums=('SKIP')

build() {
    cd "$srcdir/$pkgname-$pkgver"
    make GALAXY_PROTO=/usr/include
}

check() {
    cd "$srcdir/$pkgname-$pkgver"
    make GALAXY_PROTO=/usr/include test
}

package() {
    cd "$srcdir/$pkgname-$pkgver"
    export PREFIX=/usr
    make DESTDIR="$pkgdir" GALAXY_PROTO=/usr/include install
    # the headless CI smoke run needs a writable XDG_RUNTIME_DIR under checkpkg;
    # nothing is installed from it
    rm -rf "$pkgdir/usr/local"
}
