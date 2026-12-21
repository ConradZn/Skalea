# Zen Browser window controls on macOS

This optional stylesheet reserves space for the native window controls next to the sidebar button. It replaces Zen’s monochrome dots with the native controls. Tested in Zen 1.27.1b on macOS Tahoe at 1.333×. Firefox has not been tested.

## Install

1. Open `about:support` in Zen and reveal the active profile folder in Finder.
2. Open `about:config` and set `toolkit.legacyUserProfileCustomizations.stylesheets` to `true`. Note the previous value.
3. Inside the profile folder, create a folder named `chrome` if needed. Copy `userChrome.css` there. If that file exists, back it up and append the supplied CSS to it.
4. Quit Zen with Command-Q and reopen it.

## Remove

Remove the added CSS or restore your backup. Restore the previous preference value if no other custom styles need it. Quit and reopen Zen.
