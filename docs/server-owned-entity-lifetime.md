# Server-owned entity lifetime

Delegated simulation (`ReplicationManager::SetDelegation`) hands an entity to
the client best placed to simulate it by making that client the entity's
owner. Ownership lets the owner write the entity's owner components
(`ecs::Writer::Owner`, `Transform` among them). It never lets the owner
destroy the entity: with MafiaNet's ECS replication only the server creates
and destroys replicated entities. A stack of items on the ground can be moved
by its simulator, never made to disappear.

There is nothing to opt into. The `CanOwnerDestroy()` override of the old
`NetworkEntity` is gone with the class. A client that wants an entity gone
asks the server, with an RPC, and the server removes it with
`World::Destroy(id)`. Clients apply the server's despawns as usual.

Everything else a delegated entity needs is the delegation feature's: the
simulator writes the owner components, the server keeps what it decides in
server components (`ecs::Writer::Server`), and a server write to an owner
component is followed by `ReplicationManager::ForceState(id)`.

## Verification

`builds\build.bat RunFrameworkTests 64`: the replication authority tests
cover owner writes and the server's destruction applied on a client.
