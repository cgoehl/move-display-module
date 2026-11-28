/*
 * Move Display: start and stop move-display-d, which mirrors the Move's
 * screen to external receivers over Wi-Fi, and manage the receivers' ssh
 * keys (a Tab5 starts the daemon itself with one, docs/SSH_START.md).
 *
 * Controls:
 *   Jog turn   - select a row
 *   Jog click  - start / stop the daemon, open the key list, add / remove
 *   Back       - leave (the daemon keeps running), or one page back
 *
 * The daemon detaches itself, so leaving the tool does not stop it. Its
 * state (pid, status.json, log, keys/) lives in /data/UserData/move-display/.
 * See docs/SCHWUNG_INTEGRATION.md section 3.
 */

const MODULE_DIR = "/data/UserData/schwung/modules/tools/move-display";
const DAEMON = MODULE_DIR + "/move-display-d";
const STATE_DIR = "/data/UserData/move-display";
const STATUS_JSON = STATE_DIR + "/status.json";
const KEYS_JSON = STATE_DIR + "/keys.json";
/* Left by Stop: a receiver's ssh key must not restart the daemon. */
const STOPPED = STATE_DIR + "/stopped";
/* Mirror switch value from before our Start, restored on Stop. A file, so a
 * Stop in a later visit to the tool still restores it. */
const MIRROR_PREV = STATE_DIR + "/mirror_prev";

const CC_JOG_TURN = 14;
const CC_JOG_CLICK = 3;
const CC_BACK = 51;
const TICKS_PER_SEC = 44;
const LIST_ROWS = 4;

let running = false;
let clients = [];
let keys = { pending: [], added: [] };
let message = "";
let messageTicks = 0;
let ticks = 0;

/* Pages: "main", "keys" (the list), "new" (a key waiting in keys/),
 * "remove" (confirm). */
let page = "main";
let mainSel = 0; /* 0 daemon, 1 keys */
let listSel = 0;
let listTop = 0;
let target = null; /* the key "new" or "remove" is about */
let skipped = {}; /* pending files the user skipped in this visit */

function daemon(args) {
    if (typeof host_system_cmd !== "function") return -1;
    return host_system_cmd("sh -c '" + DAEMON + " " + args + "'");
}

function mirrorGet() {
    return typeof display_mirror_get === "function" ? !!display_mirror_get() : false;
}

function mirrorSet(on) {
    if (typeof display_mirror_set_shm === "function") display_mirror_set_shm(on ? 1 : 0);
}

function readFile(path) {
    try {
        return host_read_file(path) || "";
    } catch (e) {
        return "";
    }
}

function readJson(path, fallback) {
    const raw = readFile(path);
    if (!raw) return fallback;
    try {
        return JSON.parse(raw);
    } catch (e) {
        return fallback;
    }
}

function refreshStatus() {
    running = daemon("--status") === 0;
    refreshClients();
}

function refreshClients() {
    clients = running ? readJson(STATUS_JSON, {}).clients || [] : [];
}

/* The daemon lists keys/ and authorized_keys into keys.json (the tool has
 * no directory listing). */
function refreshKeys() {
    daemon("--keys");
    const k = readJson(KEYS_JSON, {});
    keys = { pending: k.pending || [], added: k.added || [] };
    if (page === "main") offerNewKey();
}

/* A key waiting in keys/ that is not added yet: ask about it. */
function offerNewKey() {
    for (const p of keys.pending) {
        if (p.ok && !p.added && !skipped[p.file]) {
            target = p;
            page = "new";
            return;
        }
    }
}

function say(text) {
    message = text;
    messageTicks = 3 * TICKS_PER_SEC;
    if (typeof host_announce_screenreader === "function") host_announce_screenreader(text);
}

/* ---- daemon ---- */

function start() {
    if (typeof host_ensure_dir === "function") host_ensure_dir(STATE_DIR);
    host_system_cmd("rm -f " + STOPPED);
    /* Remember the user's setting only once; a second Start must not record
     * our own "on" as the previous value. */
    if (!readFile(MIRROR_PREV)) host_write_file(MIRROR_PREV, mirrorGet() ? "1" : "0");
    mirrorSet(true);

    /* Fallback in case the tarball lost the executable bit. */
    host_system_cmd("chmod +x " + DAEMON);
    if (daemon("--start") === 0) {
        say("Started");
    } else {
        restoreMirror();
        say("Start failed, see daemon.log");
    }
    refreshStatus();
}

function restoreMirror() {
    const prev = readFile(MIRROR_PREV).trim();
    if (prev === "0" || prev === "1") mirrorSet(prev === "1");
    host_system_cmd("rm -f " + MIRROR_PREV);
}

function stop() {
    /* First, so a receiver cannot start it again in between. */
    if (typeof host_ensure_dir === "function") host_ensure_dir(STATE_DIR);
    host_write_file(STOPPED, "1\n");
    if (daemon("--stop") === 0) {
        restoreMirror();
        say("Stopped");
    } else {
        say("Stop failed");
    }
    refreshStatus();
}

/* ---- keys ---- */

const FILE_RE = /^[A-Za-z0-9._-]+\.pub$/;
const B64_RE = /^[A-Za-z0-9+/=]+$/;

function addKey(p) {
    if (!FILE_RE.test(p.file)) return;
    const r = daemon("--key-add " + p.file);
    if (r === 0) say("Key added");
    else if (r === 3) say("Not a public key");
    else say("Add failed, see log");
    refreshKeys();
}

function removeKey(k) {
    if (!B64_RE.test(k.key)) return;
    say(daemon("--key-remove " + k.key) === 0 ? "Key removed" : "Remove failed");
    refreshKeys();
}

/* The key list: waiting files first, then the added keys. */
function listItems() {
    const items = [];
    for (const p of keys.pending) {
        if (p.added) continue;
        items.push({ kind: p.ok ? "new" : "bad", label: p.ok ? "+ " + p.name : "! " + p.file, ref: p });
    }
    for (const k of keys.added) items.push({ kind: "added", label: "  " + k.name, ref: k });
    return items;
}

/* ---- drawing ---- */

function clientLine() {
    if (!running) return "-";
    if (clients.length === 0) return "0  (waiting)";
    const name = clients[0].name || clients[0].addr || "";
    const more = clients.length > 1 ? " +" + (clients.length - 1) : "";
    return clients.length + "  (" + name.substring(0, 12) + more + ")";
}

function keysLine() {
    const waiting = keys.pending.filter((p) => !p.added).length;
    return keys.added.length + (waiting ? "  (" + waiting + " new)" : "");
}

function printRight(y, text) {
    const w = typeof text_width === "function" ? text_width(text) : text.length * 6;
    print(126 - w, y, text, 1);
}

function header(title) {
    clear_screen();
    print(2, 1, title, 1);
    fill_rect(0, 11, 128, 1, 1);
}

function footer(left, right) {
    fill_rect(0, 51, 128, 1, 1);
    if (messageTicks > 0) {
        print(2, 54, message, 1);
        return;
    }
    print(2, 54, left, 1);
    if (right) printRight(54, right);
}

function row(y, selected, label, value) {
    print(0, y, selected ? ">" : " ", 1);
    print(8, y, label, 1);
    if (value !== undefined) print(54, y, value, 1);
}

function short(s, n) {
    s = String(s || "");
    return s.length > n ? s.substring(0, n - 1) + "~" : s;
}

function drawMain() {
    header("Move Display");
    row(14, mainSel === 0, "Daemon", running ? "RUNNING" : "stopped");
    row(23, false, "Clients", clientLine());
    row(32, false, "Mirror", mirrorGet() ? "on" : "off");
    row(41, mainSel === 1, "Keys", keysLine());
    if (mainSel === 0) footer(running ? "Click: stop" : "Click: start", "Back: exit");
    else footer("Click: keys", "Back: exit");
}

function drawKeys() {
    header("Receiver keys");
    const items = listItems();
    if (items.length === 0) {
        print(2, 15, "None. Copy a .pub to", 1);
        print(2, 25, "move-display/keys/", 1);
        print(2, 35, "(Schwung Manager)", 1);
        footer("", "Back: done");
        return;
    }
    if (listSel >= items.length) listSel = items.length - 1;
    if (listSel < listTop) listTop = listSel;
    if (listSel >= listTop + LIST_ROWS) listTop = listSel - LIST_ROWS + 1;
    for (let i = 0; i < LIST_ROWS && listTop + i < items.length; i++) {
        const it = items[listTop + i];
        row(14 + i * 9, listTop + i === listSel, short(it.label, 19));
    }
    const kind = items[listSel].kind;
    footer(kind === "new" ? "Click: add" : kind === "added" ? "Click: remove" : "Bad file", "Back");
}

function drawConfirm(title, name, left) {
    header(title);
    print(2, 18, short(name, 21), 1);
    if (page === "new") {
        print(2, 30, short("keys/" + target.file, 21), 1);
    } else {
        print(2, 30, "It can no longer", 1);
        print(2, 39, "start the daemon.", 1);
    }
    footer(left, "Back: no");
}

function draw() {
    if (page === "keys") drawKeys();
    else if (page === "new") drawConfirm("New receiver key", target.name, "Click: add");
    else if (page === "remove") drawConfirm("Remove key?", target.name, "Click: remove");
    else drawMain();
}

/* ---- input ---- */

function onTurn(dir) {
    if (page === "main") mainSel = Math.max(0, Math.min(1, mainSel + dir));
    else if (page === "keys") listSel = Math.max(0, Math.min(listItems().length - 1, listSel + dir));
}

function onClick() {
    if (page === "main") {
        if (mainSel === 0) {
            if (running) stop();
            else start();
        } else {
            page = "keys";
            listSel = 0;
            listTop = 0;
            refreshKeys();
        }
    } else if (page === "keys") {
        const it = listItems()[listSel];
        if (!it) return;
        if (it.kind === "new") addKey(it.ref);
        else if (it.kind === "added") {
            target = it.ref;
            page = "remove";
        } else say("Not a key: delete it");
    } else if (page === "new") {
        addKey(target);
        page = "main";
        offerNewKey();
    } else if (page === "remove") {
        removeKey(target);
        page = "keys";
    }
}

function onBack() {
    if (page === "main") {
        if (typeof host_exit_module === "function") host_exit_module();
    } else if (page === "new") {
        skipped[target.file] = true;
        page = "main";
        offerNewKey();
    } else if (page === "remove") {
        page = "keys";
    } else {
        page = "main";
    }
}

globalThis.init = function () {
    ticks = 0;
    message = "";
    messageTicks = 0;
    page = "main";
    mainSel = 0;
    skipped = {};
    refreshStatus();
    refreshKeys();
};

globalThis.tick = function () {
    ticks++;
    if (messageTicks > 0) messageTicks--;
    /* status.json is cheap to read; the verbs fork a shell, so less often. */
    if (ticks % TICKS_PER_SEC === 0) refreshClients();
    if (ticks % (5 * TICKS_PER_SEC) === 0) {
        refreshStatus();
        refreshKeys();
    }
    draw();
};

globalThis.onMidiMessageInternal = function (data) {
    if (!data) return;
    const status = data[0] & 0xf0;
    const d1 = data[1];
    const d2 = data[2];
    if (status !== 0xb0 || d2 === 0) return;

    if (d1 === CC_JOG_TURN) onTurn(d2 < 64 ? 1 : d2 > 64 ? -1 : 0);
    else if (d1 === CC_JOG_CLICK) onClick();
    else if (d1 === CC_BACK) onBack();
};
