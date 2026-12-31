# Microphone and camera permissions

A resource's page uses the player's microphone or camera through the standard web API. There is no binding of
ours for it:

```js
try {
    const stream = await navigator.mediaDevices.getUserMedia({ audio: true });
    const recorder = new MediaRecorder(stream, { mimeType: "audio/webm;codecs=opus" });
    // ...
    stream.getTracks().forEach((track) => track.stop()); // turns the microphone off again
} catch (error) {
    // NotAllowedError: the player said no. NotFoundError: there is no such device.
}
```

The first time, the promise waits while the player is asked. After that it answers at once with what they decided.

## What the player decides

| Answer | Kept |
| --- | --- |
| Allow | saved |
| Block | saved |
| Not now | until they leave the server |

- An answer is for one **resource** of one **server**, and for each device apart. Every resource's pages are on
  `fw://resources`, so the origin a browser would go by does not tell them apart.
- The server is the address the player joined (`host:port`), not a name or an id it gives itself: another server
  could give the same. A server that moves is asked for again.
- A request for both devices is granted whole or not at all, as `getUserMedia` wants it.
- `getDisplayMedia` (the screen and the computer's sound) is always refused.
- A frame off the view's own origin is refused, and so is a view without `LockToOrigin`. So are the host's own
  views, and everything outside a server.

The answers are saved in `media_permissions.json`, in the client's cache root or at
`InstanceOptions::mediaPermissionsPath`:

```json
{
    "version": 1,
    "permissions": [
        { "server": "play.example.org:27015", "resource": "owlpost", "microphone": "allow" }
    ]
}
```

## For a project

`Framework::GUI::MediaAccess` (`gui/media_access.h`), from `Manager::GetMediaAccess()`. **Until a project gives it a
prompt, every page that is not allowed already is refused.** Main thread only.

- `SetOnPrompt(callback)`: called with the question to show, or null when none is left (it was answered, its page
  closed, or the player left). Answer with `Answer(request->id, ...)`. One question shows at a time. When its
  devices change it comes again under another id, and the old id answers nothing.
- `GetGrants()` and `SetPermission()`: for a settings page. A page using a device it loses is reloaded, which is
  what stops the capture.
- `GetCaptures()`: the pages using a device now. Show the player: once allowed, a page starts without asking.

A prompt is only worth something if the server cannot answer it. Draw it where no script's view can cover it, and
do not take keys for an answer if scripts can post them.
