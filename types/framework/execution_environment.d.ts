/** Runtime-side flags. Available on server and client. */
declare const ExecutionEnvironment: {
    /** True in the sandboxed client scripting runtime. */
    readonly isClient: boolean;
    /** True in the authoritative server scripting runtime. */
    readonly isServer: boolean;
    /** Local Framework release version. */
    readonly frameworkVersion: string;
    /** Local mod version from InstanceOptions.modVersion; empty when unset. */
    readonly modVersion: string;
    /** Player slots the server runs with now: `maxplayers`, or the build's hard cap when that is lower, or what raiseMaxPlayers() made it. Server only. */
    readonly maxPlayers?: number;
    /**
     * Raises how many players the server takes until it stops, without disconnecting anybody; server.json is never
     * written. It cannot be lowered: a total that is not above the current one changes nothing. Server only.
     * @param total The new number of player slots, not the number to add.
     * @returns The player slots now in force, as `maxPlayers` reads.
     * @throws When the total is over what this build or the network allows, or there is not enough memory; nothing is changed then.
     */
    raiseMaxPlayers(total: number): number;
    /**
     * Raises how many connections may wait for `playerConnecting` at once, a queue's players included, until the server
     * stops; server.json is never written. How many of them one IP address may hold stays
     * `pending-connections-per-address`. It cannot be lowered: a total that is not above the current one changes
     * nothing. Server only.
     * @param total The new number of places, not the number to add.
     * @returns The places now in force.
     * @throws When the total is over what the network allows, or there is not enough memory; nothing is changed then.
     */
    raiseMaxPendingConnections(total: number): number;
};
