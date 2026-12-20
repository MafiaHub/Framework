# Scripting builtins — conventions

Every builtin under `scripting/builtins/` follows the rules below. They exist so
that scripts see one consistent surface: the same failure always fails the same
way, and the same kind of builtin always registers the same way. When you add or
edit a builtin, match these. When something here is wrong, fix the rule and sweep
the code — don't let the code drift silently.

## Namespace

All builtins live in `Framework::Scripting::Builtins`. No exceptions — value
types (`Vector3`, `Color`, …), handle types (`Entity`, `Player`, `TextLabel`),
and service APIs (`Console`, `Environment`, `Events`, `Exports`, `Imports`,
`Messages`, `Chat`) all share the namespace. A builtin that needs a type from
another subsystem forward-declares it in its own namespace; it does not move
itself out of `Builtins` to be near that type.

## Throwing

Pick the failure mode by *what kind* of thing went wrong — not by which file you
happen to be in:

| Situation | Idiom |
|---|---|
| Wrong argument count, type, or shape | `ThrowTypeError(isolate, ...)` (`scripting/engine_helpers.h`) |
| Valid call, but the world can't satisfy it (subsystem missing, resource not running, limit reached, no handler, cross-isolate, argument's object has no live connection) | `isolate->ThrowException(v8::Exception::Error(...))` |
| A method called on a stale **receiver** (`this` whose object is gone) | silent no-op (return without throwing) |

Rules:

- **Never** use `isolate->ThrowError(...)`. It is equivalent to
  `ThrowException(Exception::Error(...))` but hides the Error-vs-TypeError choice
  above. Use `ThrowTypeError` for a TypeError and spell out `ThrowException(Exception::Error(...))` otherwise.
- **Silent no-op is only for a stale receiver.** A method invoked on a handle
  whose entity was destroyed returns quietly (common during async teardown; don't
  crash the caller). Everything the *caller passes in* is different: a bad or
  stale **argument** is the caller's bug and must throw. If two builtins face the
  same bad-argument case, they must both throw — e.g. `Chat.sendToPlayer` and
  `Entity.setVisibleTo` both reject a non-player argument (`TypeError`) and a
  player with no owning connection (`Error`).
- **A missing subsystem is a state error, not a stale handle** — throw. Do not
  silently drop the call (e.g. `Chat.send` with no network peer throws, matching
  `TextLabel.create`).
- Message format: `"<Api>.<method>: <what was expected / what went wrong>"`.

## Registration

`target` is always the context's global root — there is no namespace object to
nest under, so every builtin is reachable as a bare global (`Web`, `Key`,
`Exports`, …). Names that Node's CommonJS module scope would shadow are
capitalized for that reason: `Exports`, not `exports`.

There are two legitimate `Register` shapes; a builtin uses the one that matches
what it needs, and nothing else diverges:

- **Value / handle types** — classes attached to a target object:

  ```cpp
  static void Register(v8::Isolate *isolate, v8::Local<v8::Object> target);
  ```

  These need nothing from the runtime. The pure value types
  (`Vector2/3/4`, `Quaternion`, `Color`) are registered together by
  `Builtins::RegisterValueTypes`. Handle types (`Entity`, `Player`, `TextLabel`)
  are v8pp classes and register individually because they pull in
  networking/replication and are wired up by the integration layer, not by the
  value-type helper.

- **Service APIs** — need the context and the `ResourceManager`:

  ```cpp
  static void Register(v8::Isolate *isolate, v8::Local<v8::Context> context,
                       v8::Local<v8::Object> target, ResourceManager *manager);
  ```

  `Events` is the one deliberate variation: it is a non-static member of
  `ResourceManager` (which owns the handler tables), so it is called as
  `manager.GetEvents().Register(...)` with the same argument list.

`RegisterValueTypes` registers **only** the pure value types — its name says so.
It is the counterpart to `UnregisterAll`, which additionally drops the handle
types' cached class wrappers and the cached entity objects (below) on isolate
disposal.

## Entity objects

An entity has one script object per isolate. Hand an entity to script with
`Entity::Wrap<T>(isolate, id)`, `T` being `Entity` or a handle derived from it,
never with `import_external` or `create_object` directly: the script then meets
the same object each time (`a === b`, and a property it set is still there).
The objects live in `WrapperCache` (`wrapper_cache.h`), which holds them
strongly.
Do not destroy the handle behind such an object yourself
(`v8pp::class_<T>::destroy_object`): the cache gives the same object again
until the entity is gone, and every use of it then throws. Destroying a whole
handle class while its isolate lives (`v8pp::class_<T>::destroy`, then
`T::UnregisterIsolate`) is the exception: dropping the class from its
`ClassCache` drops every object the isolate has cached, so the next request is
given a new one.

- **What goes through it**: `EntityCollection`, the `entity.state` bag (a family
  of its own, one bag object per entity), `TextLabel`, the entity of
  `entityStateChange` (`WrapEntityDefault`, or a game's `WrapScriptEntity`
  through `Entity::WrapWith`) and the player of the server's events
  (`Instance::ScriptPlayer`, which puts a game's `WrapScriptPlayer` through
  `Player::WrapPlayer`).
- **When an object is let go**: when its entity is destroyed on a server
  (`Entity::ForgetDestroyed`, a flecs observer of the Framework's own, so the
  game's `SetOnEntityDestroyed` callback stays the game's), when it streams out
  on a client (`Entity::ForgetStreamedOut`), and when the isolate is
  unregistered. `WrapperCache::Forget` enters no isolate: each one drops its
  handles the next time it is asked for an object.
- **When a cached object is replaced**: when it is not a `T` (an entity first
  wrapped as the base class gives way to the derived class asked for later),
  or, on a server, when it names an earlier entity of the same id. A script
  that kept the replaced object keeps a working handle.
- **One script class per player**: an entity has one cached object, so a game
  that hands scripts the same player as two classes (a `WrapScriptPlayer`
  that makes one class, a collection or `Entity::Wrap<T>` that makes another)
  has each request replace the other's object: every working, none `===` the
  last, and a property a script set on one is not on the next. Register one
  player class and wrap the player as it everywhere.
- **What is not cached**: a wrapper of an id that names no entity, which is a
  new object each time, since nothing would ever forget it; what
  `new Entity(id)` makes in a script; a handle rebuilt from another resource
  (`RegisterHandleTransfer`); and anything a mod builds with `import_external`
  itself.

## Value types

`Vector2/3/4`, `Quaternion` and `Color` are not v8pp classes. In script they are
JavaScript classes, defined by the script in `value_classes.cpp` that
`ValueClasses::Install` runs once per context: components are plain number
fields (doubles), own and enumerable (`Object.keys(v)` lists them, `{...v}`
copies them into a plain object), and every method is script, so `v.x` and
`a.add(b)` never enter C++. The C++ types of the same names are what a bound function takes and
returns; `v8pp::convert` copies between the two (`ValueClasses::Read` and
`ValueClasses::New`).

- **Binding a function** needs nothing special: take a `Vector3` by value or by
  `const &`, return one by value, or use the `glm` types. A `Vector3 *` or a
  non-const `Vector3 &` parameter does not build: there is no C++ object
  behind the script's vector to point at. For the same reason the types have
  no `GetClass`, and `v8pp::class_<Vector3>` does not compile for them
  (`unwrap_object`, `import_external`): the error names `ValueClasses::Read`
  and `NewInstance`.
- **A `std::variant<..., Vector3, ...>` parameter builds and never matches the
  vector.** For an object, v8pp's variant converter only tries the
  alternatives that are wrapped classes, which these types no longer are, so
  the call throws `Error: Unable to convert argument to variant.` It worked
  while they were v8pp classes. Until MafiaHub's v8pp handles it, bind the
  vector and the other types as separate overloads, or take a
  `v8::Local<v8::Value>` and ask `ValueClasses::IsInstance`. Returning such a
  variant works.
- **A `Vector3` parameter accepts instances of the class** (a script's subclass
  included) and refuses anything else with a `TypeError`. A **`glm::vec3`
  parameter accepts any object** with the fields, and reads a missing or
  non-number field as its default. A `std::optional<Vector3>` parameter takes
  `null`, `undefined` and a missing argument as empty, and refuses a value of
  another type with a plain `Error` (`expected Optional, typeof=...`): v8pp
  throws it before the vector's converter is asked.
- **Components are validated where the value reaches C++**, not where they are
  assigned: `v.x = "5"` is an ordinary assignment, and passing `v` afterwards is
  a `TypeError` (`Vector3.x must be a number`). `NaN` and the infinities are
  numbers and pass. C++ receives floats.
- **From a raw callback**, ask with `ValueClasses::IsInstance` and
  `ValueClasses::Read` (which throws that `TypeError` itself and returns false),
  and build with `Vector3::NewInstance(isolate, glm)`, which never returns an
  empty handle: at the stack's limit or in an isolate being terminated, where
  the class's script cannot run, the instance is built without it, and a
  termination stays pending. `v8pp::from_v8<Vector3>`
  is for v8pp's own use: it throws a C++ exception that leaves a `TypeError`
  behind (see `ValueClasses::Refused`).
- **Changing a class** means changing three things together: the script, the
  type's `Declare` (what the generated type declarations say) and the C++
  type's own method, which stays for C++ callers. `value_classes_ut.h` lists
  what every member answers and `scripting_catalog_ut.h` holds the declared
  surface.
- **Between resources** a value crosses as its kind and its components, as
  doubles (`RegisterTransferTypes`), and arrives as the receiving runtime's
  class. One holding a component that is not a number crosses as a plain
  object, and own properties a script added do not cross.

## Color representations

Color is not stored one way across the surface — there are four representations,
because the packed integer forms are dictated by the wire/replication payloads
they feed, which we don't get to renumber freely. Know which one an API wants:

| Where | Representation |
|---|---|
| `Color` internal (`r`/`g`/`b`/`a`, `vec()`) | floats in `[0, 1]` |
| `Color.fromRGB(r, g, b, a?)` | byte components `0–255` |
| `Chat` message `color` option | packed `0xRRGGBBAA` (uint32) |
| `TextLabel` `color` / `setColor` | packed **ARGB** `0xAARRGGBB` (uint32) |

The two packed orders differ (`RRGGBBAA` vs `AARRGGBB`) because they mirror
different existing payloads; unifying them is a wire-format change, out of scope
for a scripting-layer bump.

To spare scripts from packing bytes in the right order, **the packed-int APIs
also accept a `Color`**: `Chat.send(text, { color: new Color(...) })`
and `label.setColor(new Color(...))` each convert the Color into that API's
own packed layout. Prefer passing a `Color`; reach for the raw packed int only
when you already have one.
