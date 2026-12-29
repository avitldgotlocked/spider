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
- **Make it yours:** keys, colors, fonts, the tab bar and the status line are all yours to change, theme files restyle it all at once, and Lua plugins can add whatever's missing. Your qutebrowser userscripts work too.
- **Runs on Linux and Windows.**

## Install

spider runs on Linux and Windows. Download the package for your system from the [releases page](https://sourceror.xyz/avitld/spider/releases/latest):

- **Debian and Ubuntu:** the `.deb`.
- **Fedora:** the `.rpm`.
- **Windows 10 and 11:** the setup `.exe`.

On Windows, your configuration, `init.lua`, plugins and themes live in `%LOCALAPPDATA%\spider\`.

### Compiling from source

On Linux, first install what spider needs to build.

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
git clone https://sourceror.xyz/avitld/spider.git
cd spider
make
sudo make install
```

The first build downloads Chromium's engine (about 175 MB) and [LuaKit](https://sourceror.xyz/avitld/LuaKit), the Lua runtime spider's plugins and themes run on, so give it a few minutes. Uninstalling and making spider your default browser are covered on the [install page](https://spider.avitld.xyz/install/).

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
| `:settings` | Change settings, search engines, plugins and themes on one page |
| <kbd>?</kbd> | Show every key |

### Settings worth knowing

Change these with <kbd>:</kbd>, on the `:settings` page, or in your `init.lua`. `:set` remembers them.

| Command | |
| --- | --- |
| `:set gpu true` | Draw pages with your graphics card, which makes scrolling and video much smoother. Restart spider afterwards. If pages stay black, run `:set gpu false` and restart. |
| `:set downloads.prompt true` | Ask where to save each download, instead of saving straight to your downloads folder. |
| `:set search.url https://www.google.com/search?q=%s` | Search with something other than DuckDuckGo. `%s` is where your search goes. |
| `:set session.restore false` | Don't offer to reopen your last tabs when spider starts. |

The [guide to using spider](https://spider.avitld.xyz/usage/) covers the rest, and [Configuring](https://spider.avitld.xyz/configuring/) and [Extending](https://spider.avitld.xyz/extending/) show how to make it your own.

## Built with

- [CEF](https://bitbucket.org/chromiumembedded/cef), which brings Chromium's engine, renders the pages. spider uses [Magnetite's build of CEF](https://github.com/magnetite-browser/magnetite-cef), which adds the H.264 and AAC decoders that official CEF builds leave out, so sites that stream in those formats play. To build with official CEF instead, configure with `-DSPIDER_CEF=official`.
- [LuaKit](https://sourceror.xyz/avitld/LuaKit), a small library for embedding Lua in C programs, runs spider's configuration, plugins and themes: it loads plugins with their versions and requirements, can unload one cleanly, and merges theme files.
- [SDL2](https://www.libsdl.org/) and SDL2_ttf draw the tab bar, status bar and prompts, and [GLib](https://docs.gtk.org/glib/) drives the event loop.

## License

spider is free software under the [BSD 2-Clause License](LICENSE). CEF, Chromium and the other bundled libraries are distributed under their own licenses, installed alongside spider in `licenses/` (`/opt/spider/licenses/` on Linux, `Program Files\spider\licenses` on Windows).
