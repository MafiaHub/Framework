# Server telemetry

A server with a server token reports what it measures about itself to MafiaHub, once a minute. MafiaHub uses it to
see how a Framework or mod release behaves across servers, and to draw a server's performance charts in the MafiaHub
dashboard.

It is on by default. To turn it off, set this in the server's config file:

```json
{ "telemetry": false }
```

A server without a token (`server-token`) reports nothing: the token is what the endpoint knows the server by.
Whether the server is listed on the masterlist makes no difference.

---

## 1. What is reported

Numbers about the server process, and the versions it runs. Nothing about players beyond how many there are.

| Reported | From |
|---|---|
| Players who joined the world, player slots, connections waiting on `playerConnecting` | the peer's roster, the options, the connection gate |
| Connection requests by outcome (admitted, refused, timed out, ...) | `AdmissionStats` |
| Duration of every tick, as a histogram | `TickBreakdown::totalMs` |
| Time per tick phase (scripts, replication, network, game, other) | `TickBreakdown` |
| Tick rate the server is set to, longest wait of the script thread | `GetTickInterval()`, `scriptsWaitedMs` |
| Per resource: script time, slowest tick, heap, memory outside the heap, collector time and pauses, slow reports | `Scripting::RuntimeStats`, the 32 costliest resources |
| CPU time and resident memory of the process | the operating system |
| When the process started, and whether the run before it ended without shutting down | see below |
| Framework version and commit, mod version, operating system, architecture | `Utils::Version`, `modVersion` |

Not reported: player names, addresses or account ids, chat, script source or logs, the config file, the server's
name or password. Resource names are reported, as the label of each resource's numbers.

The server does not say which server it is. The endpoint works that out from the token, the way the masterlist does.

## 2. How it is sent

`Services::TelemetryConnector` (MafiaHub Services) has a thread of its own. The tick thread hands it every tick, and
the script thread hands it the resources' statistics every few seconds: the connector adds them up and posts one
report per interval to `https://telemetry.mafiahub.dev/v1/metrics`, as OTLP/HTTP JSON, with the token in `X-API-KEY`.

- Totals count from the start of the process, so a report that is lost costs nothing: the next one carries them.
- A report that fails, for any reason, is dropped. The server then waits twice as long before the next, up to one
  hour, and returns to its interval with the first report that is accepted. It logs one line when reports start
  failing and one when they are accepted again.
- Nothing in the tick waits on the network: `Record` is a lock and a few additions.

`InstanceOptions::Services` holds the endpoint (`telemetryUrl`) and the interval (`telemetryIntervalSeconds`,
60 by default, kept within 15 seconds and 10 minutes).

## 3. The state file

To tell a crash from a restart, the connector keeps `telemetry_state_<port>.json` in the server's working
directory: the Framework and mod version that run, and whether the server shut down. It is written when the server
starts and again when it shuts down. A start that finds a state nobody closed reports the run before it as unclean,
under the versions that run had, so a crash counts against the release that crashed.

Deleting the file is harmless: the next start reports no previous run.
