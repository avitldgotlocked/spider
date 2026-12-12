<p align="center"><img src="logo.png" width="96" alt="spider logo"></p>

<h1 align="center">spider</h1>
<p align="center"><b>A web browser you drive from the keyboard</b></p>

<p align="center">
  <a href="https://spider.avitld.xyz/">Website</a> ·
  <a href="https://spider.avitld.xyz/install/">Install</a> ·
  <a href="https://spider.avitld.xyz/usage/">Using</a> ·
  <a href="https://spider.avitld.xyz/configuring/">Configuring</a> ·
  <a href="https://spider.avitld.xyz/extending/">Extending</a>
</p>

spider stays out of your way: tabs, status bar, and the page. Inspired by dwb and qutebrowser

![spider showing the DuckDuckGo home page](screenshot.png)

## Why spider?

- **Browse without reaching for the mouse.** Scroll with <kbd>j</kbd> and <kbd>k</kbd>, go back with <kbd>H</kbd>, and press <kbd>f</kbd> to follow any link by typing its short label. If you know Vim or qutebrowser, you'll feel at home.
- **Ads and trackers blocked out of the box**, using the same filter lists as uBlock Origin.
- **Sites just work.** Pages are rendered by Chromium.
- **Private tabs** that leave nothing behind.
- **Search the way you think**, with shortcuts like `w spiders` for Wikipedia and optional suggestions as you type.
- **Remembers what matters:** your tabs, bookmarks, quick marks and a searchable history.
- **Passwords kept in your system keyring**, filled in with one key.
- **Write in your own editor:** press <kbd>Ctrl</kbd>+<kbd>e</kbd> in any text box.
- **Make it yours:** keys, colors, fonts, the tab bar and the status line are all yours to change, and Lua plugins can add whatever's missing. Your qutebrowser userscripts work too.

## Install

spider runs on Linux and is installed from source for now. First, install what it needs to build.

**Fedora:**

```
sudo dnf install gcc cmake make pkgconf-pkg-config git SDL2-devel SDL2_ttf-devel lua-devel \
  glib2-devel libpng-devel libX11-devel libsecret-devel libglvnd-devel \
  nss alsa-lib atk cups-libs
```

**Debian and Ubuntu:**

```
sudo apt install build-essential cmake pkg-config git libsdl2-dev libsdl2-ttf-dev liblua5.4-dev \
  libglib2.0-dev libpng-dev libx11-dev libsecret-1-dev libegl-dev libgles-dev \
  libnss3 libasound2-dev libatk1.0-dev libatk-bridge2.0-dev libcups2-dev libgbm-dev \
  libxkbcommon-dev libxcomposite-dev libxdamage-dev libxrandr-dev libpango1.0-dev libdrm-dev
```

Then build and install:

```
git clone https://github.com/avitldgotlocked/spider.git
cd spider
make
sudo make install
```

The first build downloads Chromium's engine (about 340 MB), so give it a few minutes. Uninstalling and making spider your default browser are covered on the [install page](https://spider.avitld.xyz/install/).

## Getting started

Start `spider`, then:

| Key | |
| --- | --- |
| <kbd>o</kbd> / <kbd>t</kbd> | Open a page or search, here / in a new tab |
| <kbd>f</kbd> | Follow a link |
| <kbd>j</kbd> <kbd>k</kbd>, <kbd>H</kbd> <kbd>L</kbd> | Scroll, back and forward |
| <kbd>Tab</kbd>, <kbd>w</kbd>, <kbd>u</kbd> | Next tab, close a tab, bring it back |
| <kbd>/</kbd> | Find on the page |
| <kbd>:</kbd> | Run a command |
| <kbd>?</kbd> | Show every key |

The [guide to using spider](https://spider.avitld.xyz/usage/) covers the rest, and [Configuring](https://spider.avitld.xyz/configuring/) and [Extending](https://spider.avitld.xyz/extending/) show how to make it your own.

## License

spider is free software. CEF and Chromium are distributed under their own licenses, installed alongside spider in `/opt/spider/licenses/`.
