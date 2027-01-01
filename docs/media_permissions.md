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

**Until a project runs a prompt, every page that is not allowed already is refused.** The Framework has one:
`Instance::GetMediaPrompt()` (`integrations/client/ui/media_prompt.h`), drawn with ImGui. It asks the question and
shows a "Recording..." sign while a page has a device on.

```cpp
// Each tick, on the main thread, once ImGui is up:
auto *prompt = GetMediaPrompt();
prompt->Update(GetWebManager()->GetMediaAccess(), playerSeesTheWorld, serverName);
if (escapePressed) {
    prompt->Dismiss(); // "Not now"
}

// After every other widget:
GetImGUI()->PushWidget([prompt]() {
    prompt->Render();
});
```

While `IsAsking()`, the project also has to:

- hold back what servers draw: `Manager::SetCompositingSuppressed(true)`, and no overlay that scripts fill;
- give mouse messages to ImGui and none to a page (`Manager::ProcessMouseEvent`), even when a view has the focus;
- show the cursor and keep input from the game;
- refuse a script that moves the cursor, which could slide it under a click.

### Its look

`SetTheme()` changes the colors, the fonts and the words that name the project's settings page and the sign. Call it
on the thread that renders:

```cpp
Framework::Integrations::Client::UI::MediaPrompt::Theme theme;
theme.accent   = 0xDBA64EFF;
theme.title    = GetImGUI()->GetFont("heading");
theme.settings = "the pause menu's settings";
prompt->SetTheme(theme);
```

To draw it another way, override either part and return yours from `Instance::CreateMediaPrompt()`. The other part
keeps the stock look:

```cpp
class MyPrompt final: public Framework::Integrations::Client::UI::MediaPrompt {
    void DrawQuestion(const Question &question, bool ready) override {
        // Name every device: Allow is for all of them.
        const auto &devices = question.devices;
        const char *what    = devices.microphone && devices.camera ? "microphone and camera" : devices.camera ? "camera" : "microphone";
        ImGui::Text("%s wants your %s", question.resource.c_str(), what);
        if (ImGui::Button("Yes")) {
            Answer(Framework::GUI::MediaAccessAnswer::Allow);
        }
        if (ImGui::Button("Not now")) {
            Answer(Framework::GUI::MediaAccessAnswer::NotNow);
        }
    }
};

std::unique_ptr<Framework::Integrations::Client::UI::MediaPrompt> CreateMediaPrompt() override {
    return std::make_unique<MyPrompt>();
}
```

It is drawn inside a window that covers the screen, takes the mouse and ignores the keyboard. An answer counts only
once the question was on screen for 0.7 seconds, and only for that question, whoever draws it.

### Without ImGui

`Framework::GUI::MediaAccess` (`gui/media_access.h`), from `Manager::GetMediaAccess()`, is what the prompt stands on.
Main thread only.

- `SetOnPrompt(callback)`: called with the question to show, or null when none is left (it was answered, its page
  closed, or the player left). Answer with `Answer(request->id, ...)`. One question shows at a time. When its
  devices change it comes again under another id, and the old id answers nothing.
- `GetGrants()` and `SetPermission()`: for a settings page. A page using a device it loses is reloaded, which is
  what stops the capture.
- `GetCaptures()`: the pages using a device now. Show the player: once allowed, a page starts without asking.

A prompt is only worth something if the server cannot answer it. Draw it where no script's view can cover it, and
do not take keys for an answer if scripts can post them.
