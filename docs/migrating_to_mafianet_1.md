# Migrating a project to MafiaNet 1.0

The Framework now replicates through MafiaNet 1.0's ECS replication. The
replicated state is a flecs world, and an entity's replicated state is its
components. This note lists what a project has to change. How replication
works is in `docs/replication_transport.md`. Threading and handles are in
`docs/migrating_to_the_packet_thread.md`.

This is a MAJOR change: client and server must both be updated.

## Removed headers and APIs

These SDK headers are gone. Nothing replaces them one for one: MafiaNet does
the work.

| Removed | Use instead |
| --- | --- |
| `networking/replication/network_entity.h` (`NetworkEntity`, field and delta serializers) | An entity type with components (below) |
| `networking/replication/interest_grid.h` | MafiaNet's interest: `Streaming`, `ConfigureGrid`, `SetInterestBudget`, `SetInterestUsesEntityRange` |
| `networking/replication/delegation.h` (`DelegationPolicy` and friends) | `ReplicationManager::SetDelegation(id, MafiaNet::DelegationPolicy)` |
| `networking/replication/transform_batch.h` | The `Transform` component, owner-written and interpolated |
| `networking/replication/replication_connection.h` | Nothing: MafiaNet tracks connections |
| `networking/rpc/state_bag_sync.h`, `networking/rpc/decline_simulation.h` | State bags travel as components; delegation is MafiaNet's |
| `utils/interpolator.h`, `utils/snapshot_buffer.h` | `ecs::Interpolate` on a component; draw `Interpolated<Transform>` |
| `utils/delay_scope.h`, `utils/slot_manager.h`, `utils/watcher.h` | Nothing |

`ReplicationManager::StreamingPeers` is gone. To learn who sees an entity,
ask MafiaNet (`MafiaNet::ecs::IsVisibleTo`) inside `World::WithFlecs`.

## Entity types are components

An entity type is a struct with a `kTypeName`. It replaces a `NetworkEntity`
subclass:

```cpp
struct Vehicle final {
    static constexpr const char *kTypeName = "MyMod::Vehicle";
    // Both peers: the components, with their MafiaNet traits.
    static void RegisterComponents(flecs::world &world) {
        world.component<Fuel>().set(MafiaNet::ecs::Replicate {}).set(MafiaNet::ecs::Codec::Bytes<Fuel>());
    }
    // Server: what a new entity starts with.
    static void Init(flecs::entity entity) {
        entity.set<Fuel>({});
    }
};
```

- Register each type with `EntityRegistry::Get().Register<T>()` before
  replication starts. Client and server must register the same set, so keep
  the list in shared code. The type id is the CRC32 of `kTypeName`, so order
  does not matter.
- Pick a writer for each component: `MafiaNet::ecs::Writer::Server` for what
  the server decides, `MafiaNet::ecs::Writer::Owner` for what the owning
  client measures.
- Only writes flecs sees replicate: `set`, or `ensure` followed by `modified`.
  `Ref::Set` and `Ref::Modify` do this for you.
- Components no type owns go through `ReplicationManager::RegisterProtocol`.

## Archetype helpers

`PlayerArchetype` and `StreamingArchetype` lose `SetupClient`. Ownership is
the server's to give, and a client reads it from the `Ownership` component.
`SetupServer` now takes the replication manager first:

```cpp
archetype.SetupServer(*replication, handle, guid);
```

`SetInterestUsesEntityRange` takes a type id
(`EntityTypeId<T>()`) instead of a type name.

## Entity ids

`EntityId` is MafiaNet's network id: a `uint64_t` made of a 32-bit index
and a 21-bit generation (`MafiaNet::ecs::NetworkId`). It fits a double
exactly, which is how scripts hold it. Never narrow it to 32 bits.

- The server knows an entity's id only while replication runs. The server
  `Instance` starts replication before any resource runs.
- An id is never given twice. MafiaNet gives a destroyed entity's index to
  a new entity once its quarantine is over, with the next generation, so
  the new entity has another id. An id kept past its entity (a number in a
  script's `Map`, a key in a service's table, a client's late request)
  resolves to nothing. The id is the index alone, a small number, only for
  an index never used before: on a server that has run for a while most
  ids are large numbers.
- A server script handle (`Scripting::Builtins::Entity` and what derives
  from it) keeps the flecs entity too (`World::Incarnation`), as a second
  check: a derived handle reaches its entity through `Resolve()` or
  `ResolveAs<T>()`.
- `IdOf(entity)` reads it; `World::Find(id)` resolves it.

## Admission

The server `Instance` sets `ServerConfig::requireAdmission`. A connection is
sent nothing until its player joins; `ClientJoin` adds `ecs::Admitted`
(`ReplicationManager::SetAdmitted`). A project with its own join flow must
admit the connection itself. It may do so from the packet thread as soon as
the connection is reported, before replication's next pass has brought the
connection into the world: the admission is kept until it arrives.

## Message ids

MafiaNet 1.0 starts application message ids at `ID_USER_PACKET_ENUM`. The
Framework defines none of its own there. A project's ids start at
`Framework::Networking::kFirstProjectMessageId`.

## Build token

The client sends its build token in its session request,
`RPC::ClientIdentity::buildToken`. The server refuses a mismatch before a
connection exists, so a separate version check after connecting is no longer
needed.

## Viewer filters

`ViewerFilter` (`only`, `except`, `exceptFollowed`) is now a component. It is
set with `ReplicationManager::SetViewerFilter` or `SetVisibleTo`. Each pass
turns it, together with `Streaming::visible`, into MafiaNet's
`ecs::ViewerFilter`. An entity hidden this way keeps its id.

## Callbacks run outside observers

`SetOnEntityDestroyed`, `SetOnOwnerChanged`, `SetOnClientDisconnect` and a
client's state change handlers run once the world is let go of, not inside
the flecs observer that saw the change. A handler may create or destroy
entities. Called with a handle held, `SetOnEntityDestroyed` fires once that
handle is let go of, not during `Destroy`.
