# Voice over Mumble

By default, voice travels over RakVoice inside the game connection. A server can move it onto a
separate Mumble connection instead: TLS for control, and UDP for voice, encrypted with OCB2-AES128
and tunnelled through the TLS connection when UDP is blocked. Voice then stops sharing the game
connection's send queue, and the relay no longer caps how many talkers one listener is sent.

The routing rule does not change. `VoiceRouter` still decides who hears whom: range, tiers, mute,
deaf, local mute and virtual worlds. So does the scripting API, on the server and on the client.
Game scripts do not change.

There are two ways to run it:

| | `embedded` (default) | `external` |
|---|---|---|
| Mumble server | inside the game server process | a murmurd the operator runs |
| Who routes | the game server, per voice packet | murmurd, to the whisper list the game server sends each client |
| Authentication | a per-player token the game server issues | the murmurd server password |
| Trust | enforced on the server | the client is trusted to whisper only to its list |

## Configuration

`server.json`:

```json
{
    "voice": {
        "backend": "mumble",
        "mumble": {
            "mode": "embedded",
            "port": 64738
        }
    }
}
```

Leaving out `voice`, or setting `"backend": "rakvoice"`, keeps RakVoice. Nothing changes then.

| Key | Mode | Default | Meaning |
|---|---|---|---|
| `voice.backend` | | `"rakvoice"` | `"rakvoice"` or `"mumble"` |
| `voice.mumble.mode` | | `"embedded"` | `"embedded"` or `"external"` |
| `voice.mumble.host` | both | `""` | The host clients connect to. Empty: the address they reached the game server on. |
| `voice.mumble.port` | both | `64738` | The TCP and UDP port. In embedded mode, 0 picks a free one, and clients are told which. |
| `voice.mumble.bind-host` | embedded | `""` | The address to bind. Empty: the game server's `host`. |
| `voice.mumble.certificate-file`, `key-file` | embedded | `""` | A PEM certificate and key. Empty: a self-signed ECDSA P-256 certificate is made at start-up. |
| `voice.mumble.max-talkers` | both | `0` | The most speakers relayed (or whispered to, in external mode) per listener, nearest first. 0 disables the server-side cap (client-side mixer limits still apply; see Limits). |
| `voice.mumble.password` | external | `""` | The murmurd server password. It is sent to every client. |
| `voice.mumble.certificate-sha256` | external | `""` | Hex SHA-256 of murmurd's certificate (DER). Clients then refuse any other. Empty: any certificate is accepted. |

A value the server cannot use stops it at start-up with a message naming the key. If the embedded
server cannot bind its port, or if both certificate paths are set and the certificate cannot be
loaded, the error is logged and voice stays on RakVoice.

### Ports and proxies

Mumble needs one TCP and one UDP port, separate from the game port. Open both in the firewall.

If players reach the game server through a proxy, forward the Mumble port through it as well, both
TCP and UDP. If voice goes through a different address than the game, set `voice.mumble.host` to
it.

With UDP blocked, voice still works: it goes through the TLS connection, as Mumble itself does.
This costs some latency under packet loss, because TCP retransmits what UDP would simply drop.

## How it works

The game server sends each client a `VoiceBackendSettings` RPC, before the voice ranges. It carries
the host, the port, and the player's token (embedded) or the server password (external), plus the
certificate fingerprint to pin. The client's `VoiceClient` then closes its RakVoice session and
opens a Mumble one (`Mumble::VoiceLink`). Capture, gates, push-to-talk, voice activation, noise
suppression, devices and mixing are unchanged: only the transport behind them changes.

Each Mumble user is named after the player's GUID, in decimal. That name is how a client matches a
voice to the avatar it should come from.

### Embedded

`VoiceServer` keeps publishing its relay table, as it does for RakVoice. The embedded server reads
that table and forwards each talker's Opus packets to the listeners it names. It never decodes
them. Voice packets also mark the talker as talking, so `Voice.isPlayerTalking` and the talking
events work as before.

The token proves which player a connection belongs to. It stays valid while the player is
connected to the game server, and is revoked when they leave, which also closes their voice
connection. A reconnect with the same token replaces the old connection.

Clients that predate the Mumble backend ignore `VoiceBackendSettings` and keep sending RakVoice.
The RakVoice relay stays attached, so they still hear each other, but they do not hear Mumble
clients, and Mumble clients do not hear them. Update clients and server together.

### External

murmurd knows nothing about positions. All players stay in its root channel, and each client
whispers to a voice target listing the players its voice should reach. The game server computes
that list with `VoiceRouter` (uncapped unless `voice.mumble.max-talkers` is set), and sends each client the changes (`VoiceWhisperTargets`)
whenever the relay table is rebuilt: at most every 250 ms, or sooner when a rule changes. Mute,
deaf, local mute, tiers and virtual worlds therefore apply too. A client whose list is empty sends
nothing at all.

The server cannot see voice that goes through murmurd. So the client reports when it starts and
stops talking (`VoiceTalkingState`), and `Voice.isPlayerTalking` and the talking events rely on
that report.

#### murmurd settings

murmurd bans an address that connects too often (`autobanAttempts`, by default 10 attempts in 120 s
bans it for 300 s). Players reaching murmurd through a proxy, or from behind one NAT, share an
address, so a busy server bans all of them at once. Set `autobanAttempts=0` in `murmur.ini`, or
raise it well above what a join rush produces.

Set `users` above `maxplayers`, and `bandwidth` to at least 72000, so clients keep their 40 kbit/s
Opus.

#### Trust

In external mode, routing is done by the clients. A modified client can talk to the whole channel,
or listen to everyone, or take another player's GUID as its name, which makes murmurd disconnect
that player (murmurd treats a second connection with the same name and no certificate as a
reconnection). The shared server password is sent to every connecting client and does not identify current
players: former players may retain or share it after leaving, so rotate the murmurd password
whenever access needs to be revoked.

To make normal talking impossible, so that a client can only whisper, deny `Speak` and allow
`Whisper` on the root channel's ACL. This still does not stop a modified client from whispering to
anyone. Use embedded mode where that matters: there, the server routes every packet itself.

## Limits

- On this branch, the client still mixes the 6 nearest talkers it hears (`kMaxAudibleTalkers`).
  The Mumble transport delivers everyone in range, and decodes everyone it receives. PR #476
  removes the client-side cap.
- One voice channel: the embedded server has no channels, ACLs or text chat. It only carries voice.
- Positional audio comes from the game, not from Mumble's positional data, which is not sent.
- A stock Mumble client can connect to the embedded server with a player's token as its password.
  It then talks and listens as that player, where that player's avatar stands. A token is as
  private as the player's session.

## Testing against murmurd

`FrameworkTests` includes `voice_mumble_murmur`, which is skipped unless `FW_MUMBLE_TEST_SERVER`
names a running murmurd:

```sh
apt install mumble-server
systemctl disable --now mumble-server
mkdir -p /var/tmp/fwmurmur && cat > /var/tmp/fwmurmur/murmur.ini <<'EOF'
database=/var/tmp/fwmurmur/murmur.sqlite
host=127.0.0.1
port=64740
serverpassword=fwtest-pass
autobanAttempts=0
EOF
chown -R mumble-server: /var/tmp/fwmurmur
mumble-server -fg -ini /var/tmp/fwmurmur/murmur.ini &
# Run from the repository root (or run ./FrameworkTests from build/bin):
FW_MUMBLE_TEST_SERVER=127.0.0.1:64740:fwtest-pass FW_TEST_FILTER=voice_mumble ./build/bin/FrameworkTests
```

## Code

| Where | What |
|---|---|
| `voice/voice_backend.h` | `server.json` settings and their validation |
| `voice/mumble/protocol.*` | message framing, the protobuf subset, legacy UDP voice packets |
| `voice/mumble/crypt_state.*` | OCB2-AES128 with Mumble's nonce handling, on OpenSSL's AES |
| `voice/mumble/client_connection.*` | the client connection: TLS, UDP, pings, tunnel fallback |
| `voice/mumble/voice_session.*` | a connection plus Opus encoding and per-speaker decoding |
| `voice/mumble/voice_link.*` | what `VoiceClient` holds: settings, reconnection, whisper list |
| `voice/server/mumble_server.*` | the embedded server |
| `voice/server/mumble_voice_host.*` | `VoiceServer`'s Mumble half: tokens, the embedded server, whisper lists |

The protocol code was written from Mumble's protocol documentation and shares no code with murmurd,
uMurmur or Mumble.

`crypt_state.cpp` follows the nonce window and the XEX* countermeasures of Mumble's
`CryptStateOCB2`. It carries Mumble's BSD-3-Clause notice, and is checked against the OCB2 test
vectors Mumble's own tests use. Rogaway's OCB patents were abandoned in 2021.
