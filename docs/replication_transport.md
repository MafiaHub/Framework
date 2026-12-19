# Replication transport

Replication runs on MafiaNet 1.0's ECS replication (`mafianet/ecs.h`). The
replicated state is a flecs world that the `ReplicationManager` owns, and
MafiaNet sends what changes in it. Client and server must run the same
Framework protocol major. The Framework no longer has a transport of its own:
ReplicaManager3, RPC4, the transform batch and the interest grid are gone.

## What MafiaNet does

- **Change detection.** A component with `ecs::Replicate` is sent when flecs
  sees it change: `set`, or `ensure` followed by `modified`. A write that
  skips change detection is not sent.
- **Spawns and despawns.** A server entity is spawned on a client when it
  enters that client's interest and despawned when it leaves it or is
  destroyed. Only the server creates and destroys replicated entities.
- **Writers.** Each component is written by the server (`ecs::Writer::Server`)
  or by the entity's owner (`ecs::Writer::Owner`). The server drops an owner
  component written by any other client. `ecs::CorrectOwner`
  (`ReplicationManager::ForceState`) pushes the server's values to the owner.
- **Audience.** `ecs::Audience::All` reaches every client that sees the
  entity, `ecs::Audience::Owner` only its owner. State bags use this for
  `PublicState` and `OwnerState`.
- **Interest.** Entities have an `ecs::Spatial` point and connections an
  `ecs::InterestObserver` with enter and leave radii and a dimension. The
  manager fills both from `Transform` (on the X/Z ground plane) and `Streaming` every pass, so a game
  only sets those two components.
- **Interpolation.** A component with `ecs::Interpolate` gets an
  `Interpolated<T>` on clients that do not control the entity. `Transform`
  has one: draw `Interpolated<Transform>` for remote entities.
- **Delegated simulation.** `ecs::Delegated` (`SetDelegation`) lets the
  server elect a nearby client to simulate an entity; the elected client
  becomes its owner.

## What the Framework adds

`ReplicationManager` keeps the Framework's model on top of MafiaNet:

- entity types: `EntityRegistry`, with a type id that is the CRC32 of
  `kTypeName`, sent once in `EntityType`;
- ids both peers share: `EntityId`, MafiaNet's network id
  (`ecs::GetNetworkId`, resolved with `ecs::FindByNetworkId`; `IdOf(entity)`).
  The server has it while replication runs, from the moment the entity is
  `ecs::Replicated` (`World::Create`), so the server `Instance` starts
  replication before any resource runs. It is an index and a generation: a
  destroyed entity's index is given again once MafiaNet's quarantine is over,
  with the next generation, so an id is never given twice and one kept past
  its entity resolves to nothing. RPC payloads and state changes name entities
  by it;
- avatars: `SetViewer` makes an entity a connection's avatar, the entity
  interest is centred on;
- `Streaming` (range, dimension, always visible, visible, dependency) mapped
  onto MafiaNet's interest components, plus `SetViewerFilter`, `SetVisibleTo`,
  per-type budgets (`SetInterestBudget`) and `SetInterestUsesEntityRange`. The
  viewer filter and `Streaming::visible` become MafiaNet's `ecs::ViewerFilter`,
  which replication evaluates for every client, later ones included;
- ownership by guid (`SetOwner`, MafiaNet's `ecs::SetOwner`), also for a
  connection replication has not seen yet;
- admission: the server `Instance` turns on `ServerConfig::requireAdmission`
  and adds `ecs::Admitted` when a player joins (`ClientJoin`), so a connection
  that has not joined is sent nothing; a client learns that its initial
  snapshot is in from `ecs::SnapshotApplied`;
- state bags, carried as components;
- the `World` handles that let other server threads reach the world safely
  (`docs/server_threading.md`).

## One pass per tick

`ReplicationManager::Update` runs one pass of the flecs world on the tick
thread: MafiaNet's receive phase, the game's systems, the simulate phase and
the send phase. It holds the world for writing throughout. Replication shares
the peer with the Framework's packet loop (`ecs::ServerConfig::sharedPeer`),
which keeps polling it; `NetworkPeer::Update` leaves `ID_ECS_REPLICATION` to
the replication module.

## Build check

The client's build token is the first field of its session request
(`RPC::ClientIdentity::buildToken`), which MafiaNet sends inside the
encrypted handshake. `NetworkServer` reads it before anything else and
refuses a mismatch with `RakPeerInterface::RejectSession`, giving the fixed
reason `NetworkPeer::kWrongVersionRefusal`; the client reports that refusal
as `DisconnectionReason::WRONG_VERSION`. A refused peer never has a
connection, so nothing replicates to it and no verdict or timeout is needed.

The Framework defines no raw message ids of its own. A project's raw message
ids start at `kFirstProjectMessageId` (`ID_USER_PACKET_ENUM`).

## Tests

`builds\build.bat RunFrameworkTests 64` runs the replication tests (authority,
rate bands, threads, state bags) without sockets. MafiaNet's own tests cover
change detection, interest and interpolation.
