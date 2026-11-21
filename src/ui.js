/*
 * Move Display: start and stop move-display-d, which mirrors the Move's
 * screen to an external ESP32 OLED over Wi-Fi.
 *
 * Controls:
 *   Jog click  - start / stop the daemon
 *   Back       - leave (the daemon keeps running)
 *
 * The daemon detaches itself, so leaving the tool does not stop it. Its
 * state (pid, status.json, log) lives in /data/UserData/move-display/.
 * See docs/SCHWUNG_INTEGRATION.md section 3.
 */

const MODULE_DIR = "/data/UserData/schwung/modules/tools/move-display";
const DAEMON = MODULE_DIR + "/move-display-d";
const STATE_DIR = "/data/UserData/move-display";
const STATUS_JSON = STATE_DIR + "/status.json";
/* Mirror switch value from before our Start, restored on Stop. A file, so a
 * Stop in a later visit to the tool still restores it. */
const MIRROR_PREV = STATE_DIR + "/mirror_prev";

const CC_JOG_CLICK = 3;
const CC_BACK = 51;
const TICKS_PER_SEC = 44;

let running = false;
let clients = [];
let message = "";
let messageTicks = 0;
let ticks = 0;

function daemon(verb) {
    if (typeof host_system_cmd !== "function") return -1;
    return host_system_cmd("sh -c '" + DAEMON + " --" + verb + "'");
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

function refreshStatus() {
    running = daemon("status") === 0;
    refreshClients();
}

function refreshClients() {
    clients = [];
    if (!running) return;
    const raw = readFile(STATUS_JSON);
    if (!raw) return;
    try {
        clients = JSON.parse(raw).clients || [];
    } catch (e) {
        clients = [];
    }
}

function say(text) {
    message = text;
    messageTicks = 3 * TICKS_PER_SEC;
    if (typeof host_announce_screenreader === "function") host_announce_screenreader(text);
}

function start() {
    if (typeof host_ensure_dir === "function") host_ensure_dir(STATE_DIR);
    /* Remember the user's setting only once; a second Start must not record
     * our own "on" as the previous value. */
    if (!readFile(MIRROR_PREV)) host_write_file(MIRROR_PREV, mirrorGet() ? "1" : "0");
    mirrorSet(true);

    /* Fallback in case the tarball lost the executable bit. */
    host_system_cmd("chmod +x " + DAEMON);
    if (daemon("start") === 0) {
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
    if (daemon("stop") === 0) {
        restoreMirror();
        say("Stopped");
    } else {
        say("Stop failed");
    }
    refreshStatus();
}

function clientLine() {
    if (!running) return "-";
    if (clients.length === 0) return "0  (waiting)";
    const name = clients[0].name || clients[0].addr || "";
    const more = clients.length > 1 ? " +" + (clients.length - 1) : "";
    return clients.length + "  (" + name.substring(0, 12) + more + ")";
}

function printRight(y, text) {
    const w = typeof text_width === "function" ? text_width(text) : text.length * 6;
    print(126 - w, y, text, 1);
}

function draw() {
    clear_screen();
    print(2, 1, "Move Display", 1);
    fill_rect(0, 11, 128, 1, 1);
    print(2, 15, "Daemon", 1);
    print(52, 15, running ? "RUNNING" : "stopped", 1);
    print(2, 25, "Clients", 1);
    print(52, 25, clientLine(), 1);
    print(2, 35, "Mirror", 1);
    print(52, 35, mirrorGet() ? "on" : "off", 1);
    fill_rect(0, 46, 128, 1, 1);
    if (messageTicks > 0) {
        print(2, 52, message, 1);
    } else {
        print(2, 52, running ? "Click: stop" : "Click: start", 1);
        printRight(52, "Back: exit");
    }
}

globalThis.init = function () {
    ticks = 0;
    message = "";
    messageTicks = 0;
    refreshStatus();
};

globalThis.tick = function () {
    ticks++;
    if (messageTicks > 0) messageTicks--;
    /* status.json is cheap to read; --status forks a shell, so less often. */
    if (ticks % TICKS_PER_SEC === 0) refreshClients();
    if (ticks % (5 * TICKS_PER_SEC) === 0) refreshStatus();
    draw();
};

globalThis.onMidiMessageInternal = function (data) {
    if (!data) return;
    const status = data[0] & 0xf0;
    const d1 = data[1];
    const d2 = data[2];
    if (status !== 0xb0 || d2 === 0) return;

    if (d1 === CC_JOG_CLICK) {
        if (running) stop();
        else start();
    } else if (d1 === CC_BACK) {
        if (typeof host_exit_module === "function") host_exit_module();
    }
};
