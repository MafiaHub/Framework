import { lstatSync, readdirSync, readFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { basename, dirname, join } from "node:path";

/** Contents of `<pid>.json` written by Framework::Devtools::InstanceFile, plus file metadata. */
export interface Instance {
    pid: number;
    role: string;
    name: string;
    port: number;
    token: string;
    startedAt: string;
    /** Instance file path and mtime (ms), used to detect when the command list should be refetched. */
    file: string;
    mtimeMs: number;
}

/** Mirrors the C++ side: `$FW_DEV_DIR/fwdev/instances`, else `<os temp>/fwdev/instances`. */
export function instancesDir(): string {
    const base = process.env.FW_DEV_DIR || tmpdir();
    return join(base, "fwdev", "instances");
}

/** `kill(pid, 0)`: ESRCH means gone; EPERM means it exists but belongs to someone else. */
export function isAlive(pid: number): boolean {
    try {
        process.kill(pid, 0);
        return true;
    } catch (e) {
        return (e as NodeJS.ErrnoException).code === "EPERM";
    }
}

/** Current uid on POSIX; undefined on Windows (per-user %TEMP%, no ownership checks). */
const myUid = process.getuid?.();

/**
 * POSIX: `dir` must be a real directory (not a symlink) owned by us with no group/other bits, so that
 * no other local user can plant instance files in it (shared /tmp, FW_DEV_DIR). The Framework enforces the
 * same rule before it writes. Always true on Windows.
 */
export function isTrustedDir(dir: string): boolean {
    if (myUid === undefined) {
        return true;
    }
    try {
        const st = lstatSync(dir);
        return st.isDirectory() && st.uid === myUid && (st.mode & 0o077) === 0;
    } catch {
        return false;
    }
}

function parse(file: string): Instance | undefined {
    try {
        const st = lstatSync(file);
        // Regular files we own only: skips symlinks and files planted by other users.
        if (!st.isFile() || (myUid !== undefined && st.uid !== myUid)) {
            return undefined;
        }
        const mtimeMs = st.mtimeMs;
        const j = JSON.parse(readFileSync(file, "utf8")) as Partial<Instance>;
        if (!Number.isInteger(j.pid) || (j.pid as number) <= 0 || !Number.isInteger(j.port) || typeof j.name !== "string" || typeof j.token !== "string") {
            return undefined;
        }
        return {
            pid: j.pid as number,
            role: String(j.role ?? ""),
            name: j.name,
            port: j.port as number,
            token: j.token,
            startedAt: String(j.startedAt ?? ""),
            file,
            mtimeMs,
        };
    } catch {
        return undefined; // unreadable, half-written or malformed
    }
}

/**
 * Live instances in `dir`, sorted by pid. Skips unreadable, foreign-owned or symlinked files and dead
 * pids; returns nothing if `dir` (or its `fwdev` parent) is not trusted (see isTrustedDir).
 */
export function listInstances(dir: string): Instance[] {
    if (!isTrustedDir(dir)) {
        return [];
    }
    const parent = dirname(dir);
    if (basename(parent) === "fwdev" && !isTrustedDir(parent)) {
        return [];
    }
    let entries: string[];
    try {
        entries = readdirSync(dir);
    } catch {
        return [];
    }
    const out: Instance[] = [];
    for (const e of entries) {
        if (!e.endsWith(".json")) {
            continue;
        }
        const inst = parse(join(dir, e));
        if (inst && isAlive(inst.pid)) {
            out.push(inst);
        }
    }
    return out.sort((a, b) => a.pid - b.pid);
}
