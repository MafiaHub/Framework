/** The running server's own limits. What it changes lasts until the server stops; server.json is never written. Server only. */
declare const Server: {
    /**
     * Raises how many players the server takes, without disconnecting anybody. It cannot be lowered: a total that is
     * not above the current one changes nothing. Restarting the server goes back to `maxplayers`.
     * @param total The new number of player slots, not the number to add.
     * @returns The player slots now in force, as `ExecutionEnvironment.maxPlayers` reads.
     * @throws When the total is over what this build or the network allows, or there is not enough memory; nothing is changed then.
     */
    raiseMaxPlayers(total: number): number;
    /**
     * Raises how many connections may wait for `playerConnecting` at once, a queue's players included. How many of them
     * one IP address may hold stays `pending-connections-per-address`. It cannot be lowered: a total that is not above
     * the current one changes nothing. Restarting the server goes back to `pending-connections`.
     * @param total The new number of places, not the number to add.
     * @returns The places now in force.
     * @throws When the total is over what the network allows, or there is not enough memory; nothing is changed then.
     */
    raiseMaxPendingConnections(total: number): number;
};
