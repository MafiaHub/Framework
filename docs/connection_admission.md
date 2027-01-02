# Connection admission

A server script decides whether a player may join **before the connection
exists**. The request waits inside MafiaNet's session handshake: the player
holds no player slot, is not counted as online, and is sent nothing -- no
resource list, no download, no world, no body. This is the framework's
`playerConnecting` event, FiveM's `playerConnecting` with deferrals under
another name.

```js
Events.on("playerConnecting", async (connection) => {
    connection.update("Checking the whitelist...");
    const entry = await whitelist.lookup(connection.accountId); // DB, HTTP, anything async
    if (!entry) {
        return connection.reject("You are not on the whitelist. Apply at example.org");
    }
    // Returning without rejecting lets the player in.
});
```

---

## 1. Where it sits

```
client                                        server
  | -- connect (transport, join password) ------>|  MafiaNet: a pending-session slot, not a player slot
  | -- ID_SESSION_CONFIG_REQUEST (identity) ---->|  interactive: surfaced to the framework
  |                                               |  account signature checked; a bad one is refused here
  |                                               |  playerConnecting ... handlers settle
  |<-- ID_SESSION_CONFIG_STATUS (update(), 0..n) -|  restarts the session timeout on both ends
  |<-- ID_SESSION_CONFIG (session config) --------|  AcceptSession: the connection now exists
  |    or ID_SESSION_CONFIG_REJECTED (reason) ----|  RejectSession: it never will
  | -- resource list, download, ClientJoin, spawn barrier
```

The identity (`RPC::ClientIdentity`: build token, nickname, ids, ticket,
account proof) is the client's MafiaNet **session payload**, carried in the
connection request itself. The request travels inside MafiaNet's encrypted
handshake: it is sent once the transport connection is up, and with
`EncryptionMode::Required` (the default, which the Framework keeps) every
connected datagram is encrypted, so neither the identity nor the build token
can be read off the wire. The
server's session config (the replicated `server.json` subset) is the accept's
payload, so a client only learns the level and the mod config once it is let
in.

The build token is checked first, by `NetworkServer` itself, before the
request reaches `OnSessionRequest` or any script (see
[replication_transport.md](replication_transport.md#build-check)). Everything
after acceptance is the framework's own handshake: `ServerResources`, the
asset download, `ClientJoin`, the spawn barrier (`ClientSpawnReady`, answered
by `ServerSpawnReady`). None of it can start for a refused player, because a refused player
never has a connection to run it over.

---

## 2. Why MafiaNet

A connection used to take a player slot from its first packet: a peer that
stalled anywhere in the handshake held a slot, and it counted in the masterlist
and console as online. Deciding admission on top of such a connection only
moves the problem.

MafiaNet's interactive session handshake, extended for this
(`SetMaximumPendingSessions`, `SetSessionTimeout`, `SendSessionStatus`,
`ID_SESSION_CONFIG_STATUS`, `ID_SESSION_CONFIG_ABANDONED`), holds the request
in a **pending pool** beside the player slots:

- `maxPlayers` bounds connected players only. Waiting requests are not counted
  by `NumberOfConnections()`, so neither the masterlist nor the console shows
  them.
- The pool bounds how many requests may wait (`pending-connections`, 32 by
  default) and how many one IP address may hold
  (`pending-connections-per-address`, 4; 0 for no bound). Both are config and
  command-line keys (`InstanceOptions::pendingConnections`,
  `pendingConnectionsPerAddress`). A flood of stalled handshakes fills the pool
  and is refused there; players keep their slots.
- The pool also bounds a script's queue: every queued player holds a place in
  it, beside the handshakes still in flight, and players behind one address
  share that address's bound. Each place reserves memory when the server
  starts, as a player slot does.
- Both can be raised while the server runs (see
  [Raising the limits](#raising-the-limits)).
- A request may start while the server is full, which is what lets a script
  queue people. Letting one in still needs a free slot: a full server refuses it
  with "The server is full." -- and MafiaNet refuses an accept past
  `SetMaximumIncomingConnections` on its own as a backstop.

### Raising the limits

A script can make room for more people without a restart, and nobody is
disconnected:

```js
ExecutionEnvironment.raiseMaxPlayers(200);           // 200 in all, not 200 more
ExecutionEnvironment.raiseMaxPendingConnections(64); // how many may wait for playerConnecting
```

- It lasts until the server stops. `server.json` is never written, and the next
  start goes back to `maxplayers` and `pending-connections`.
- Both take the new **total**, so a resource that restarts and asks again adds
  nothing. They return the limit now in force.
- A limit cannot be lowered: a total that is not above the current one changes
  nothing. Restart the server to lower it.
- They throw, with nothing changed, over the build's own limit
  (`InstanceOptions::maxPlayersHardCap`), when `maxplayers`, `max-downloading`
  and `pending-connections` together pass 65535, or when memory runs out.
- `pending-connections-per-address` stays as configured.

`ExecutionEnvironment.maxPlayers`, the server list, the info endpoint, the
console's `status` and the telemetry follow. How many downloads run at once does
not: that is set when the server starts, and more players joining at the same
moment wait longer for theirs
([asset_download.md](asset_download.md#why-a-join-is-never-refused-for-load)).
A mod does the same through `Instance::GetPlayerLimits()`, from any thread, and
reads the limits there: `GetOptions()` keeps what the server started with.

The memory for the added places is taken by the call and given back when the
server stops.

---

## 3. The decision

`playerConnecting` gets one `PendingConnection`. Handlers may return a Promise,
and the request waits for all of them:

| What happens | Result |
|---|---|
| Every handler returned, every Promise fulfilled, nobody called `reject` | admitted, if a player slot is free |
| No slot free | refused: "The server is full." |
| `connection.reject(reason?)` | refused with `reason` (or "The server refused the connection.") |
| A handler throws, or its Promise rejects | refused: "The server could not check your connection. Try again later." -- the error goes to the server log |
| Handlers not settled within `admissionTimeoutMs` (30 s) | refused: "The server did not answer in time. Try again later." |
| The player gives up, or the transport drops | `ID_SESSION_CONFIG_ABANDONED`; forgotten, `isPending()` turns false |
| The request carried no identity (another build) | refused: "Your client could not be identified. Update it and try again." |
| The account proof is missing, malformed or does not verify | refused: "Your client could not prove its account. Update it and try again." -- before any script runs |
| The request was signed more than 5 minutes from the server's clock | refused, telling the player how far their clock is off |
| The same signed request arrives twice | refused: "This connection request was already used. Try again." |
| One IP address asks more than `connectionAttemptBurst` (16) times at once, then more than `connectionAttemptRate` (0.2) a second | refused: "Too many connection attempts from your address. Wait a minute and try again." -- before the signature is checked |
| The server already remembers 65536 requests still inside their 5 minutes | refused: "The server is busy checking connections. Try again in a minute." -- a remembered request is never forgotten early, or it could be replayed |
| No `playerConnecting` handler at all | admitted at once |

A resource that is not running has no handlers. When the one that checks
connections stops, on an uncaught error, `process.exit()` or a limit
(`docs/scripting_resource_isolation.md`), requests made after that are admitted
without its check. `"errorBehavior": "restart"` starts it again after an
error or a limit, but not after `process.exit()`. Keep what must always hold (a
password, a ban list) in the server itself.

For a request that a handler was asked about, the gate **fails closed**: an
error, a rejection or no answer refuses the player. Decisions are applied once
per server tick, never from inside the script call. `connection.update(message)`
shows the player one line and restarts both the gate's timeout and MafiaNet's
session timeout, so a queue that keeps its players informed is never timed out.

A decision answers the request it was made for, never the client's next one: a
client keeps its guid while it runs, so `NetworkServer` numbers the requests
(`GetSessionRequest`), and `AcceptRequest` / `RejectRequest` ignore an answer to
one the client has given up. MafiaNet itself accepts by guid; a client that
connects on the answer to its earlier request is dropped as it connects.

MafiaNet keeps a waiting request 15 s longer than the gate's timeout, so the
player always reads the gate's reason rather than a silent drop. The client
waits up to two minutes for an answer; it is always the server that decides.

### How a request ends

Each request `playerConnecting` was raised for ends in one of two ways: the
player joins, or `playerJoinAborted` is raised with a connection of the same
`id` and a reason. It is not the same object: each event hands a resource its
own copy, so match the two by `id`. `accountId` does not name a request either,
as one account can have several open. A queue can free the place it held at once instead of asking
`isPending()` over and over, or waiting out a timeout for a player who closed
the game during the download.

A server that shuts down, and a resource that stops, get no event for the
requests still open: let go of what is kept outside the script then.

| Reason | |
|---|---|
| `left` | gave up, or the transport dropped, before being let in |
| `refused` | `connection.reject()` |
| `failed` | a handler threw, or its Promise rejected |
| `timedOut` | the handlers did not settle in time |
| `full` | the handlers let the player in, and no player slot was free, then or when the download was done |
| `disconnected` | let in, then gone or kicked before `ClientJoin` |

```js
Events.on("playerConnecting", async (connection) => {
    await queue.waitForPlace(connection.id);
});
Events.on("playerJoinAborted", (connection, reason) => {
    queue.release(connection.id);
});
```

Nothing waits on these handlers. A request the server refused before
`playerConnecting`, and one no handler was asked about, raises neither event.
"Joined" is the framework's `ClientJoin`: a mod that turns a player away after
that does it in its own `OnPlayerConnect`, and says so itself.

---

## 4. `PendingConnection`

| Member | |
|---|---|
| `id` | the number of this request, never given to another while the server runs |
| `nickname` | the name the player asked to join under |
| `accountId` | the account the player **proved** (section 5); the same value `player.accountId` reads once they are in |
| `steamId`, `epicId`, `discordId`, `discordName`, `hardwareId` | as reported by the client; empty when absent |
| `ticket` | the `ticket` of the client's launch link, untouched |
| `language` | the language the player's game runs in, a BCP 47 tag (`en`, `pt-BR`) from the client's `Instance::GetLanguage`, which the project overrides. Reported by the client and checked for its shape only, so a modified client can send a tag `Intl` throws on; empty when it sent none, or text that does not look like a tag |
| `ip` | remote address, no port |
| `reject(reason?)` | refuse; reason up to 512 bytes |
| `update(message)` | status line up to 256 bytes; restarts the timeout |
| `isPending()` | false once decided or the player left |

**Only `accountId` is verified.** Every other identifier is what the client
said about itself: `steamId` is read from an environment variable the launcher
sets and is not checked against Steam, and a Discord id is public, so a modified
client can claim anyone's. Key bans, whitelists, saved data and permissions on
`accountId`; the others are for display and logs.

---

## 5. Accounts

A player's account is a key pair their client keeps, not an id it reports.

- The client creates an Ed25519 key the first time it connects
  (`InstanceOptions::accountKeyPath`, by default `<cacheRoot>/account.key`) and
  signs every connection request with it: all the fields above, the time, and a
  random nonce (`networking/account_key.h`).
- The server checks the signature on the request as it arrived, before it
  sanitizes anything or raises `playerConnecting`. It refuses a request signed
  more than `AccountProofVerifier::kMaxClockSkewSeconds` (5 minutes) from its own
  clock, and one it has already let through.
- `accountId` is the first 128 bits of SHA-256 over the public key, as 32 hex
  characters: the same on every server, and no client can produce it without the
  private key.

What it does not cover:

- **Platform accounts.** It proves the player holds a key, not that they own a
  Steam or Discord account. Link those to an `accountId` some other way (a
  Discord OAuth flow on your website, an in-game code) before trusting the link.
- **A lost key is a lost account.** Nothing recovers it. A project should tell
  players where it is (`Instance::GetAccountKeyPath`) so they can back it up.
- **The wire is not encrypted.** Someone who can intercept and block a player's
  traffic can use the request before the player does, within its 5 minutes. So
  can a malicious server the player is connecting to, by relaying the request
  to another server live. Closing that needs an encrypted transport the
  signature is bound to.

---

## 6. Passing a ticket

The project puts it in `CurrentState::ticket` before `ConnectToServer`. KCDC
takes it from its launch link:

```
kcdc://play.example.org:27015?nickname=Jan&ticket=6f1c2e...
```

Percent-encode it (`+` decodes to a space). It is capped at
`ClientIdentity::kMaxTicketLength` (2048 bytes); a longer one is dropped whole
rather than cut.

---

## 7. Integrating a project

- **Server**: nothing to do. `InstanceOptions::admissionTimeoutMs`,
  `pendingConnections` and `pendingConnectionsPerAddress` tune it, and
  `connectionAttemptRate` / `connectionAttemptBurst` bound requests per address
  (raise them when many players share one, as at a LAN event).
  `NetworkServer::SetSessionConfig` is still how a project publishes its session
  config; it is now sent with each accept.
- **Client**: point `InstanceOptions::accountKeyPath` somewhere players do not
  clear to fix a download, and show them `GetAccountId()` so they can give it to
  staff. Set `CurrentState::ticket` if the project has a launch link.
  Override `OnAdmissionStatus` to show the server's lines while waiting; KCDC
  draws a card with a Leave button over its menu backdrop. A refusal arrives as
  `DisconnectionReason::CONNECTION_REFUSED` with the server's text.

This needs MafiaNet with the pending-session extensions, and is a netcode
change (MAJOR): the identity moved from a post-download RPC into the connection
request, and `ClientJoin` is new.
