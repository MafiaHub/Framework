/** How the game's frames went over the last 5 seconds. */
interface FrameStats {
    /** Average frames per second. */
    fps: number;
    /** The longest frame, in milliseconds. */
    longestMs: number;
    /** How many frames took longer than 50 ms. */
    slowFrames: number;
}

/**
 * How well the game runs for the local player. **Client only** — not available
 * on the server; send the numbers there with an event if it needs them.
 *
 * @example
 * setInterval(() => {
 *     const { fps, longestMs, slowFrames } = Frames.getStats();
 *     console.log(`${fps.toFixed(0)} fps, longest ${longestMs.toFixed(1)} ms, ${slowFrames} slow`);
 * }, 5000);
 */
declare const Frames: {
    /**
     * Measures the frames of the last 5 seconds. Time the game spends without
     * updating the client, such as a loading screen in some games, counts as
     * one long frame.
     *
     * @returns The measurements, all `0` until the first frame of the session
     * has passed.
     */
    getStats(): FrameStats;
};
