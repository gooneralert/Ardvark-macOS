// Ardvark Launcher

const invoke = window.__TAURI__?.core?.invoke;

const PERMISSION_POLL_MS = 2000;

const ICON_CHECK = `<svg viewBox="0 0 16 16" fill="none" stroke="currentColor" stroke-width="1.9" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><path d="M3.1 8.5 6.4 11.8 12.9 4.7"/></svg>`;

const DEMO_INSTALLS = [
    {
        path: "/Applications/Roblox.app",
        label: "Roblox",
        version: "0.751.0.7511605",
        signed: true,
        running: false,
    },
    {
        path: "~/Library/Application Support/Froststrap/Versions/version-9949074535e54a0f/RobloxPlayer.app",
        label: "Froststrap",
        version: "0.751.0.7511605",
        signed: false,
        running: false,
    },
];

const DEMO_PERMISSIONS = [
    {
        id: "accessibility",
        label: "Accessibility",
        detail: "Allow Ardvark to control the mouse and keyboard.",
        granted: false,
    },
    {
        id: "inputMonitoring",
        label: "Input Monitoring",
        detail: "Allow Ardvark to read keyboard input.",
        granted: false,
    },
];

const state = {
    installs: [],
    permissions: [],
    permissionsGranted: false,
    permissionsLoaded: false,
    permissionSignature: "",
    permissionPolling: false,
    pollTimer: null,
    busy: null,
    loading: true,
    preview: !invoke,
};

const els = {
    app: document.getElementById("app"),
    list: document.getElementById("installList"),
    message: document.getElementById("message"),
    messageText: document.getElementById("messageText"),
    signBtn: document.getElementById("signBtn"),
    launchBtn: document.getElementById("launchBtn"),
    signLabel: document.getElementById("signLabel"),
    launchLabel: document.getElementById("launchLabel"),
    refreshBtn: document.getElementById("refreshBtn"),
    countBadge: document.getElementById("countBadge"),
    previewBadge: document.getElementById("previewBadge"),
    topStatus: document.getElementById("topStatus"),
    topStatusText: document.getElementById("topStatusText"),
    permissionsPanel: document.getElementById("permissionsPanel"),
    permissionList: document.getElementById("permissionList"),
};

function formatError(error) {
    let text;
    if (typeof error === "string") {
        text = error;
    } else if (error && typeof error === "object" && "message" in error) {
        text = String(error.message);
    } else {
        try {
            text = JSON.stringify(error);
        } catch {
            text = String(error);
        }
    }
    return text.replace(/\s+/g, " ").trim();
}

function setMessage(text, tone = "idle") {
    const value = text || "";
    els.messageText.textContent = value;
    els.message.dataset.tone = tone;
    els.message.title = value;
}

function el(tag, className, text) {
    const node = document.createElement(tag);
    if (className) node.className = className;
    if (text != null) node.textContent = text;
    return node;
}

function makeBadge(text, kind) {
    return el("span", `badge ${kind}`, text);
}

function joinLabels(labels) {
    if (labels.length <= 1) return labels[0] || "";
    return `${labels.slice(0, -1).join(", ")} and ${labels[labels.length - 1]}`;
}

function installSource(path) {
    if (!path) return "";
    if (path.includes("Froststrap")) return "Froststrap version folder";
    const parent = path.replace(/\/[^/]+$/, "");
    return parent || path;
}

function skeletonRow() {
    const row = el("li", "install-row skeleton-row");
    row.setAttribute("aria-hidden", "true");
    const main = el("div", "install-main");
    main.append(el("span", "skeleton-line w1"), el("span", "skeleton-line w2"));
    row.append(main);
    return row;
}

function emptyState() {
    const item = el("li", "empty");
    item.append(
        el("p", "empty-title", "No Roblox install found"),
        el("p", "empty-hint", "Install Roblox or Froststrap, then refresh."),
    );
    return item;
}

function installRow(install) {
    const row = el("li", "install-row");
    if (install.path) row.title = install.path;

    const main = el("div", "install-main");
    const meta = [install.version ? `v${install.version}` : "", installSource(install.path), install.running ? "Running" : ""]
        .filter(Boolean)
        .join(" · ");
    main.append(
        el("span", "install-name", install.label || "Roblox"),
        el("span", "install-meta", meta || "Installed"),
    );

    const badges = el("div", "install-badges");
    badges.append(makeBadge(install.signed ? "Signed" : "Needs signing", install.signed ? "signed" : "unsigned"));

    row.append(main, badges);
    return row;
}

function renderList() {
    els.list.replaceChildren();

    if (state.loading) {
        els.list.append(skeletonRow(), skeletonRow());
        return;
    }

    if (!state.installs.length) {
        els.list.append(emptyState());
        return;
    }

    state.installs.forEach((install) => {
        els.list.append(installRow(install));
    });
}

function permissionRow(perm) {
    const row = el("li", "permission-row");

    const main = el("div", "permission-main");
    const label = el("span", "permission-label", perm.label || perm.id || "Permission");
    const detail = el("span", "permission-detail", perm.detail || "");
    if (perm.detail) detail.title = perm.detail;
    main.append(label, detail);

    const action = el("div", "permission-action");
    if (perm.granted) {
        action.append(makeBadge("Allowed", "allowed"));
    } else {
        const btn = el("button", "mini-btn", "Open Settings");
        btn.type = "button";
        btn.title = `Open macOS System Settings for ${perm.label || perm.id}`;
        btn.setAttribute("aria-label", `Open Settings for ${perm.label || perm.id}`);
        btn.addEventListener("click", () => handleOpenSettings(perm.id));
        action.append(btn);
    }

    row.append(main, action);
    return row;
}

function allowedRow(perms) {
    const row = el("li", "permission-row is-allowed");
    row.innerHTML = ICON_CHECK;
    const main = el("div", "permission-main");
    const labels = perms.map((perm) => perm.label).filter(Boolean);
    const one = labels.length === 1;
    main.append(
        el("span", "permission-label", joinLabels(labels)),
        el("span", "permission-detail", `${one ? "It is" : "They are"} allowed. Change ${one ? "it" : "them"} in System Settings.`),
    );
    row.append(main);
    return row;
}

function updateTopStatus() {
    if (state.loading) {
        els.topStatus.hidden = true;
        return;
    }

    const perms = Array.isArray(state.permissions) ? state.permissions : [];
    const missing = state.permissionsLoaded ? perms.filter((perm) => !perm.granted).length : 0;
    const unsigned = state.installs.filter((install) => !install.signed).length;

    let tone = "good";
    let text = "All set";
    if (state.installs.length === 0) {
        tone = "warn";
        text = "No installs found";
    } else if (state.permissionsLoaded && missing > 0) {
        tone = "warn";
        text = missing === 1 ? "1 permission missing" : `${missing} permissions missing`;
    } else if (unsigned > 0) {
        tone = "warn";
        text = unsigned === 1 ? "1 install needs signing" : `${unsigned} installs need signing`;
    }

    els.topStatus.hidden = false;
    els.topStatus.dataset.tone = tone;
    els.topStatusText.textContent = text;
}

function renderPermissions() {
    const perms = Array.isArray(state.permissions) ? state.permissions : [];
    const showPanel = state.permissionsLoaded && perms.length > 0;
    const missing = perms.filter((perm) => !perm.granted).length;

    els.permissionsPanel.hidden = !showPanel;
    els.app.classList.toggle("has-permissions", showPanel && missing > 0);
    els.permissionList.replaceChildren();

    if (showPanel) {
        if (missing > 0) {
            perms.forEach((perm) => {
                els.permissionList.append(permissionRow(perm));
            });
        } else {
            els.permissionList.append(allowedRow(perms));
        }
    }

    updateTopStatus();
}

function render() {
    renderList();

    const busy = Boolean(state.busy);
    els.signBtn.disabled = state.preview || busy || state.loading || state.installs.length === 0;
    els.launchBtn.disabled = state.preview || busy || state.loading;

    // Point the primary button at the action the user needs next.
    const needsSigning = state.installs.some((install) => !install.signed);
    els.signBtn.classList.toggle("is-primary", needsSigning);
    els.launchBtn.classList.toggle("is-primary", !needsSigning);

    els.signBtn.setAttribute("aria-busy", String(state.busy === "sign"));
    els.launchBtn.setAttribute("aria-busy", String(state.busy === "launch"));

    els.signLabel.textContent = state.busy === "sign" ? "Signing..." : "Sign Roblox";
    els.launchLabel.textContent = state.busy === "launch" ? "Launching..." : "Launch Ardvark";

    els.refreshBtn.disabled = state.preview || busy || state.loading;
    els.previewBadge.hidden = !state.preview;

    const showCount = !state.loading && state.installs.length > 0;
    els.countBadge.hidden = !showCount;
    els.countBadge.textContent = showCount ? String(state.installs.length) : "";

    updateTopStatus();
}

function defaultMessage() {
    if (!state.installs.length) {
        return "No Roblox install found. Install Roblox or Froststrap, then refresh.";
    }

    const unsigned = state.installs.some((install) => !install.signed);
    if (unsigned) return "Sign Roblox closes Roblox, signs every install, then reopens it.";
    return "All installs are signed. Launch Ardvark when you are ready.";
}

async function refresh() {
    if (state.preview) {
        state.installs = DEMO_INSTALLS;
        state.loading = false;
        render();
        return true;
    }

    try {
        const status = await invoke("roblox_status");
        state.installs = Array.isArray(status?.installs) ? status.installs : [];
        state.loading = false;
        render();
        return true;
    } catch (error) {
        state.loading = false;
        render();
        setMessage(`Could not read installs: ${formatError(error)}`, "error");
        return false;
    }
}

async function loadPermissions() {
    if (state.preview || state.permissionPolling) return false;
    // Once everything is granted, stop probing so no Ardvark helper is spawned.
    if (state.permissionsGranted) return true;
    state.permissionPolling = true;

    try {
        const data = await invoke("permissions_status");
        const perms = Array.isArray(data?.permissions)
            ? data.permissions.map((perm) => ({
                  id: perm?.id ?? "",
                  label: perm?.label ?? "",
                  detail: perm?.detail ?? "",
                  granted: Boolean(perm?.granted),
              }))
            : [];
        const allGranted = Boolean(data?.all_granted);
        const signature = JSON.stringify([allGranted, perms]);

        if (signature !== state.permissionSignature) {
            state.permissionSignature = signature;
            state.permissions = perms;
            state.permissionsGranted = allGranted;
            state.permissionsLoaded = true;
            renderPermissions();
        }
        return true;
    } catch {
        // Keep the last known permission state. Never overwrite the status line.
        return false;
    } finally {
        state.permissionPolling = false;
    }
}

function startPermissionPolling() {
    if (state.preview || state.pollTimer) return;

    state.pollTimer = window.setInterval(() => {
        if (document.hidden || state.permissionPolling) return;
        loadPermissions();
    }, PERMISSION_POLL_MS);

    document.addEventListener("visibilitychange", () => {
        if (!document.hidden) loadPermissions();
    });
    window.addEventListener("focus", () => loadPermissions());
}

async function handleRefresh() {
    if (state.busy || state.loading) return;
    state.loading = state.installs.length === 0;
    render();
    setMessage("Checking Roblox installs...", "busy");
    const ok = await refresh();
    if (ok) setMessage(defaultMessage(), "idle");
}

async function handleSign() {
    if (state.busy || state.preview || state.loading || !state.installs.length) return;
    state.busy = "sign";
    render();
    setMessage("Closing Roblox and signing every install...", "busy");

    try {
        const result = await invoke("sign_roblox");
        const outcomes = Array.isArray(result?.outcomes) ? result.outcomes : [];
        const signedCount = outcomes.filter((item) => item?.ok).length;
        const failed = outcomes.filter((item) => !item?.ok);
        const errors = Array.isArray(result?.errors) ? result.errors.filter(Boolean).map(formatError) : [];

        const parts = [];
        if (signedCount > 0) {
            parts.push(`Signed ${signedCount} installation${signedCount === 1 ? "" : "s"}.`);
        }
        // Put launcher-level hints (like the App Management fallback) first so
        // the message clamp cannot hide them behind long per-install errors.
        for (const extra of errors) parts.push(extra);
        if (failed.length > 0) {
            const names = failed
                .map((item) => `${item.label || item.path || "Roblox"}${item.error ? `: ${item.error}` : ""}`)
                .join("; ");
            parts.push(`Could not sign ${names}.`);
        }
        if (result?.reopened) parts.push("Roblox reopened.");

        const tone = failed.length || errors.length ? "error" : "success";
        state.busy = null;
        await refresh();
        loadPermissions();
        setMessage(parts.join(" ") || "Signing finished.", tone);
    } catch (error) {
        state.busy = null;
        await refresh();
        setMessage(`Signing failed: ${formatError(error)}`, "error");
    }
}

async function handleLaunch() {
    if (state.busy || state.preview || state.loading) return;
    state.busy = "launch";
    render();
    setMessage("Opening Ardvark...", "busy");

    try {
        const result = await invoke("launch_ardvark");
        state.busy = null;
        render();
        setMessage(result?.already_running ? "Ardvark is already running." : "Ardvark launched.", "success");
    } catch (error) {
        state.busy = null;
        render();
        setMessage(`Launch failed: ${formatError(error)}`, "error");
    }
}

async function handleOpenSettings(id) {
    if (!id) return;

    if (state.preview) {
        // Preview only: toggle the demo permission so both UI states can be seen.
        state.permissions = state.permissions.map((perm) => (perm.id === id ? { ...perm, granted: true } : perm));
        state.permissionsGranted = state.permissions.every((perm) => perm.granted);
        renderPermissions();
        if (state.permissionsGranted) setMessage("Permissions accepted.", "success");
        return;
    }

    try {
        await invoke("open_permission_settings", { which: id });
    } catch (error) {
        setMessage(`Could not open System Settings: ${formatError(error)}`, "error");
    }
}

async function init() {
    els.signBtn.addEventListener("click", handleSign);
    els.launchBtn.addEventListener("click", handleLaunch);
    els.refreshBtn.addEventListener("click", handleRefresh);

    if (state.preview) {
        state.permissions = DEMO_PERMISSIONS.map((perm) => ({ ...perm }));
        state.permissionsGranted = state.permissions.every((perm) => perm.granted);
        state.permissionsLoaded = true;
        await refresh();
        renderPermissions();
        setMessage("Preview only. Open Ardvark Launcher to sign Roblox or launch Ardvark.", "idle");
        return;
    }

    render();
    setMessage("Checking Roblox installs...", "busy");
    const ok = await refresh();
    if (ok) setMessage(defaultMessage(), "idle");
    await loadPermissions();
    startPermissionPolling();
}

init();
