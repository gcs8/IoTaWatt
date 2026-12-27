/*
 * Steadfast web UI: the menu bar shared by every page, and the colour theme.
 *
 * A page includes bootstrap.min.css, bootstrap.min.js and this file, and puts <nav id="iotanav"></nav>
 * where the bar goes. On the main page (index.htm) the Setup, Status and Tools entries call its own
 * functions; on the other pages they go to the main page, which opens the section named after the
 * '#' (e.g. "/#inputs"). Files opens in the same tab; only the message log (a text file, read
 * beside the page it explains) opens a tab of its own.
 *
 * The theme follows the system's light/dark setting (Bootstrap's data-bs-theme on <html>).
 */
(function () {
    "use strict";

    // Every request from these pages says it comes from them: the device requires this header on
    // requests that change something, which other web sites can't send (webServer.cpp, S28).
    var xhrOpen = XMLHttpRequest.prototype.open;
    XMLHttpRequest.prototype.open = function () {
        var r = xhrOpen.apply(this, arguments);
        try { this.setRequestHeader("X-IotaWatt-Request", "1"); } catch (e) { }
        return r;
    };

    var dark = window.matchMedia ? window.matchMedia("(prefers-color-scheme: dark)") : null;
    function applyTheme() {
        document.documentElement.setAttribute("data-bs-theme", dark && dark.matches ? "dark" : "light");
    }
    applyTheme();
    if (dark && dark.addEventListener) dark.addEventListener("change", applyTheme);

    // Main page sections: key (the '#' in links), label, and index.htm function that opens it.
    var setup = [
        ["device", "Device", "configDevice"],
        ["inputs", "Inputs", "configInputs"],
        ["outputs", "Outputs", "configOutputs"],
        ["integrators", "Integrators", "configIntegrators"],
        ["uploaders", "Data uploaders", "buildWebServer"],
        ["proxy", "HTTPS proxy server", "setProxy"],
        ["passwords", "Passwords", "setPasswords"],
        ["burden", "Burden resistors", "configBurden"]
    ];
    var pageTitle = document.title;
    var docsBase = "https://gcs8.github.io/IoTaWatt/";
    var docsVersion = "";                                   // set by setVersion once Status knows it

    var tools = [
        ["files", "Files", null, "edit.htm"],
        ["messages", "Message log", null, "iotawatt/iotamsgs.txt?textpos=-10000", true],   // its last 10,000 bytes, own tab
        ["backup", "Backup and restore", "toolsBackup"],
        ["wifi", "Wi-Fi", "toolsWiFi"],
        ["update", "Firmware update", "toolsUpload"],
        ["restart", "Restart", "toolsRestart"],
        ["recovery", "Recovery", null, "/recovery"]             // in flash, works whatever is on the card
    ];
    var sections = {};
    setup.concat(tools).concat([["status", "Status", "statusBegin"]]).forEach(function (s) {
        if (s[2]) sections[s[0]] = s[2];
    });

    function isMain() { return !!document.getElementById("mainBody"); }     // index.htm (known once the body is parsed)
    var page = location.pathname.replace(/^.*\//, "") || "index.htm";

    function el(tag, attrs, text) {
        var e = document.createElement(tag);
        for (var k in attrs) e.setAttribute(k, attrs[k]);
        if (text !== undefined) e.textContent = text;
        return e;
    }

    // A menu entry: a main page section, or a page of its own (s[3]), in this tab unless it asks for a
    // tab of its own (s[4]: the message log).
    function entry(s, cls) {
        var a;
        if (s[3]) {
            a = el("a", { "class": cls, href: s[3] }, s[1]);
            if (s[0] === "docs") a.setAttribute("data-docs", "");   // Help → Documentation (its own tab)
            if (s[0] === "docs" || s[4]) { a.target = "_blank"; a.rel = "noopener"; }
            if (page === s[3]) { a.classList.add("active"); a.removeAttribute("target"); }
        } else if (isMain()) {
            a = el("a", { "class": cls, href: "#" + s[0], "data-section": s[0] }, s[1]);
            a.addEventListener("click", function (e) {       // also when the '#' is already this one
                e.preventDefault();
                if (a.classList.contains("disabled")) return;
                if (open(s[0])) { history.replaceState(null, "", "#" + s[0]); shownHash = location.hash; }
            });
        } else {
            a = el("a", { "class": cls, href: "index.htm#" + s[0] }, s[1]);
        }
        return a;
    }

    function dropdown(label, items) {
        var li = el("li", { "class": "nav-item dropdown" });
        li.appendChild(el("a", { "class": "nav-link dropdown-toggle", href: "#", role: "button",
                                 "data-bs-toggle": "dropdown", "aria-expanded": "false" }, label));
        var ul = el("ul", { "class": "dropdown-menu dropdown-menu-end" });
        items.forEach(function (s) {
            var item = el("li");
            item.appendChild(entry(s, "dropdown-item"));
            ul.appendChild(item);
        });
        li.appendChild(ul);
        return li;
    }

    function navItem(s) {
        var li = el("li", { "class": "nav-item" });
        li.appendChild(entry(s, "nav-link"));
        return li;
    }

    // Help → Documentation: the docs of the firmware this device runs (e.g. 26_12_00),
    // otherwise the latest docs. The docs site's 404 page sends an unknown version to the same page
    // under latest/, so a local or unpublished build still lands somewhere useful.
    function docsUrl() { return docsBase + encodeURIComponent(docsVersion || "latest") + "/"; }

    function build(nav) {
        nav.classList.add("navbar", "navbar-expand-md");
        var box = el("div", { "class": "container-fluid" });
        var brand = el("a", { "class": "navbar-brand", href: "index.htm" });
        brand.appendChild(el("span", { "class": "iotanav-logo" }, "Steadfast"));
        brand.appendChild(el("span", { id: "iotanavName", "class": "iotanav-name" }));
        brand.appendChild(el("span", { "class": "iotanav-description" }, "firmware for IoTaWatt® hardware"));
        box.appendChild(brand);
        var toggler = el("button", { "class": "navbar-toggler", type: "button", "data-bs-toggle": "collapse",
                                     "data-bs-target": "#iotanavMenu", "aria-controls": "iotanavMenu",
                                     "aria-expanded": "false", "aria-label": "Menu" });
        toggler.appendChild(el("span", { "class": "navbar-toggler-icon" }));
        box.appendChild(toggler);
        var menu = el("div", { "class": "collapse navbar-collapse", id: "iotanavMenu" });
        var ul = el("ul", { "class": "navbar-nav" });
        ul.appendChild(navItem(["status", "Status", "statusBegin"]));
        ul.appendChild(dropdown("Setup", setup));
        ul.appendChild(dropdown("Tools", tools));
        var help = [ ["docs", "Documentation", null, docsUrl()] ];
        ul.appendChild(dropdown("Help", help));
        menu.appendChild(ul);
        box.appendChild(menu);
        nav.appendChild(box);

        // On a phone, close the menu after a choice.
        menu.addEventListener("click", function (e) {
            if (e.target.matches("a:not(.dropdown-toggle)") && menu.classList.contains("show") && window.bootstrap) {
                window.bootstrap.Collapse.getOrCreateInstance(menu).hide();
            }
        });
    }

    // Main page: open a section (the '#'; Status when there is none), once the configuration is loaded.
    // Returns whether it opened: the page refuses while a form is open and the user keeps it.
    var configReady = false;
    var shownHash = "";                                  // the '#' of the section on show
    function open(key) {
        if (!isMain() || (!configReady && key !== "restart")) return false;
        var fn = sections[key] || sections.status;
        if (typeof window[fn] === "function" && typeof window.mainMenuButton === "function") {
            return window.mainMenuButton(null, window[fn]) !== false;
        }
        return false;
    }
    // The address changed ('#' typed, Back, Forward): open that section, or put the address back.
    function route() {
        if (open(location.hash.replace(/^#/, ""))) shownHash = location.hash;
        else if (configReady) history.replaceState(null, "", location.pathname + location.search + shownHash);
    }

    window.iotanav = {
        // The firmware version, once it is known (Status): the Documentation link follows it.
        setVersion: function (v) {
            if (!v || v == docsVersion) return;
            docsVersion = v;
            document.querySelectorAll("a[data-docs]").forEach(function (a) {
                a.href = docsUrl() + a.getAttribute("data-docs");
            });
        },

        // Keep both digits of each field, just as in the release tag.
        version: function (v) {
            return /^\d{2}_\d{2}_\d{2}$/.test(v) ? v.replace(/_/g, ".") : v || "";
        },
        setName: function (name) {
            var n = document.getElementById("iotanavName");
            if (n) n.textContent = name || "";
            document.title = name ? name + " · " + pageTitle : pageTitle;
        },
        configLoaded: function () {
            var links = document.querySelectorAll("#iotanav a[data-section]");
            for (var i = 0; i < links.length; i++) {
                links[i].classList.remove("disabled");
                links[i].removeAttribute("aria-disabled");
            }
            configReady = true;
            route();
        },
        // The main page has no configuration, or is loading it: its sections can't open (Restart and Files
        // still can, to fix it).
        configFailed: function () {
            configReady = false;
            var links = document.querySelectorAll("#iotanav a[data-section]");
            for (var i = 0; i < links.length; i++) {
                if (links[i].getAttribute("data-section") === "restart") continue;
                links[i].classList.add("disabled");
                links[i].setAttribute("aria-disabled", "true");
            }
        },
        // The main page closed its section (cancel, save, ...): show Status rather than an empty page.
        home: function () {
            if (!configReady) return;
            setTimeout(function () {
                var body = document.getElementById("mainBody");
                if (body && body.style.display === "none") {
                    if (location.hash) history.replaceState(null, "", location.pathname + location.search);
                    shownHash = "";
                    open("status");
                }
            }, 0);
        }
    };
    window.addEventListener("hashchange", route);

    // "/" ends here with ?fallback=missing:<theme> when the chosen theme can't be shown.
    function explain(nav) {
        var lost = /[?&]fallback=missing:([a-z][a-z0-9-]*)(?:&|$)/.exec(location.search);
        if (!lost) return;
        var box = el("div", { "class": "alert alert-warning m-2", role: "status" },
                     "The theme \"" + lost[1] + "\" is missing or damaged, so this is the built-in UI. ");
        box.appendChild(el("a", { "class": "alert-link", href: "/recovery#themes" }, "Repair it in Recovery"));
        nav.parentNode.insertBefore(box, nav.nextSibling);
    }

    function start() {
        var nav = document.getElementById("iotanav");
        if (!nav) return;
        build(nav);
        if (isMain()) explain(nav);
        if (!isMain()) {
            var x = new XMLHttpRequest();
            x.onload = function () {
                try { window.iotanav.setName(JSON.parse(x.responseText).device.name); } catch (e) { }
            };
            x.open("GET", "/status?device=yes");
            x.send();
        }
    }
    if (document.readyState === "loading") document.addEventListener("DOMContentLoaded", start);
    else start();
})();
