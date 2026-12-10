// daylapse focus logger — reports the active window to daylapse-focusd.
//
// KWin runs this inside its own scripting engine; it can only talk to the
// outside world over D-Bus, which is exactly what daylapse-focusd listens for.
// Every activation writes one line to ~/.local/share/daylapse/focus.log, and
// the frame index joins those lines against frame timestamps.
//
// Install (see README): copy this directory to ~/.local/share/kwin/scripts/,
// then enable the plugin in kwinrc and ask KWin to reconfigure.

function note(win) {
    if (!win) {
        return;
    }
    // Dialogs and popups have no useful class of their own.
    if (win.normalWindow === false) {
        return;
    }
    var cls = win.resourceClass ? String(win.resourceClass) : "";
    var caption = win.caption ? String(win.caption) : "";
    if (cls === "" && caption === "") {
        return;
    }
    callDBus("org.daylapse.Focus", "/Focus", "org.daylapse.Focus", "Note", cls, caption);
}

workspace.windowActivated.connect(note);

// Record what is in front right now, so the log starts with a true value
// instead of waiting for the next switch.
note(workspace.activeWindow);
