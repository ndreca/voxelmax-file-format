# Animation files

A scene keeps motion in an optional UTF-8 JSON file named `animations.vmaxa`, alongside `scene.json`. Geometry, rest transforms, parenting and the IK rig belong to the scene. The sidecar targets those scene nodes by UUID. Renaming a node leaves its animation intact. If you mint new node IDs when copying a scene, remap the tracks, the composition and any runtime actor `rootID` together.

## Follow a clip from disk to the screen

Open [Beacon’s scene](../Samples/Beacon.vmax/scene.json) and [its complete animation file](../Samples/Beacon.vmax/animations.vmaxa) side by side.

1. Find the Beacon object's `id` in `scene.json`. The track's `targetID` is that UUID. The `data` filename points to the beacon's voxels; the clip name is for display.
2. Find **Beacon lift** in `clips`. Its `duration` is one second, its `frameRate` is 24 and its `loopMode` is `loop`. The three keys are at **0, 0.5 and 1 second** (frames 0, 12 and 24).
3. Read the position track's middle key. Its additive Z offset is three voxel units above the object's rest position. Linear interpolation gives an offset of 1.5 at 0.25 seconds. At one second it returns to the initial pose. The yellow **Apex** marker labels the middle key's time.
4. Resolve `scene_composition[0].clip_id` to the clip's own `id`, and `element_id` to the scene node that owns playback. A composition can assign different clips to different roots in the same scene.
5. To make the lift higher, change only the middle key's `value.vector3.z` to 5 in a **copy** of the sidecar. Keep the IDs. Frame 12 now has an offset of five voxel units; the loop still closes at frame 24.

## Wire fields for a numeric clip

Use the field names exactly as printed. JSON keys inside a clip generally use camelCase; the top-level version and scene assignment use snake_case.

| Record | Fields to write |
| --- | --- |
| Library | Integer `format_version`, array `clips` (may be omitted when empty), optional array `scene_composition`, optional `runtime`. The sidecar version is independent of the integer `v` in `scene.json`. |
| Clip | UUID `id`, string `name`, number `duration` in seconds, number `frameRate` (24 in the example), `loopMode` (`once`, `hold`, `loop`), arrays `tracks` and `markers`. Both arrays are required, even when empty. Clip IDs are unique in the file. |
| Track | UUID `id`, scene node UUID `targetID` (an object or group), string `channel`, array `keyframes`. Optional `rotationInterpolation` (`quaternion`) and `samplingConvention` (`blockbench`) carry special rotation/import behavior. Track IDs are unique in the clip, and a clip has at most one track per target and channel. |
| Key | UUID `id`, numeric `time` in seconds, tagged `value`, string `interpolation`. Keep times finite, in ascending order and distinct on each track. Use a unique key ID within its track. |
| Marker | UUID `id`, `time` in seconds, string `name`, integer `color`; all four are required. Values 0–7 mean blue, green, yellow, orange, red, purple, pink and gray, respectively. |
| Clip assignment | UUIDs `element_id` and `clip_id`. Optional `start_time` defaults to 0 seconds, `playback_speed` to 1. Omit `repeat_count` to follow the clip, use 0 to repeat continuously or a positive integer for that many cycles. `clip_id` must name a clip in the file. Assign a root once. |

### Channels and units

| Channel | Tagged value | Meaning |
| --- | --- | --- |
| `position` | `{"kind":"vector3","vector3":{"x":0,"y":0,"z":3}}` | Add the parent-local offset, in voxels, to the rest transform. |
| `rotation` | `vector3` | Parent-local Euler **degrees**, added per component to the node's rest Euler angles. The rotation is composed as Rz·Ry·Rx (X applied first) about the node's pivot (`t_pf`, `t_pa`, `t_po` in [scene.json](scene-json.md#9-placement)). Scene rest rotation `t_r` uses axis-angle **radians**. Quaternion tracks can carry `{"kind":"quaternion","quaternion":{"x":0,"y":0,"z":0,"w":1}}` with `rotationInterpolation:"quaternion"`. |
| `scale` | `vector3` | Multiply the rest scale per axis. Identity is (1,1,1). |
| `visibility` | `{"kind":"boolean","boolean":true}` | Absolute visible state. Hold the Boolean until the next key. |
| `ikTarget` | `vector3` | An absolute IK goal. `targetID` is the chain's effector node, and the goal is expressed in the local frame of the topmost ancestor of the chain. Evaluating it requires the scene hierarchy, the joint limits (group key `ikl` in `scene.json`) and a compatible solver. |

The value union also accepts `{"kind":"scalar","scalar":0.5}`. A value's kind must suit its channel. Preserve custom channel names and data, including `ikBend`, when your reader doesn't evaluate them.

### Sampling a segment

Each key has an `interpolation`: `step`, `linear`, `catmullrom` or `bezier`. New smooth keys use `catmullrom`. Before the first key a track has the first key's value; at an exact key time it has that key's value; after the last key it has the last key's `postValue`, or its value. An optional `postValue` supplies the outgoing value after its key's instant.

The segment between a lower and an upper key is sampled by the first rule that applies:

1. A quaternion track uses spherical linear interpolation and ignores easing, Catmull-Rom and Bezier.
2. If the lower key has an `easingCurve`, the segment interpolates linearly from the lower key's outgoing value to the upper value, with progress remapped by the curve. This applies to `step` keys too.
3. If either key is `catmullrom`, the segment is Catmull-Rom.
4. If either key is `bezier`, the segment is Bezier.
5. A `step` lower key holds its outgoing value until the upper key.
6. Otherwise the segment is linear from the lower key's outgoing value to the upper value.

Catmull-Rom is the uniform form (tension 0.5) in value space, ignoring key spacing. At the ends of a track the missing neighbour repeats the endpoint; in a `loop` clip with three or more keys the neighbours wrap, which assumes the last key repeats the first.

An `easingCurve` on the lower key stores four normalized controls `x1,y1,x2,y2`, each clamped to 0–1, for example `{"x1":0.42,"y1":0,"x2":0.58,"y2":1}`. This curve remaps time on the segment. A linked `easingPresetID` is a UUID that points at a preset in the user's own app settings, not at anything in the scene; evaluate `easingCurve` and carry the ID through. The Bezier value handles `bezierLeft` and `bezierRight` are separate: each contains `timeOffset` and `valueOffset` vectors, one component per axis. A Bezier segment uses the lower key's `bezierRight` and the upper key's `bezierLeft`. `timeOffset` is in seconds relative to its key and is clamped into the segment; `valueOffset` is in channel units. Preserve `samplingConvention:"blockbench"` when present. Rendering all these curves with ordinary linear interpolation changes the motion.

### IK, imported animations and compatibility

Write the lowest version that represents everything in a document. Voxel Max writes 1 for plain numeric clips like the Beacon, 5 as soon as a document uses any extended field (`bezier` keys, quaternion values, `postValue`, expressions, `runtimeSourcePayload`, `rotationInterpolation`, `samplingConvention`, `runtime`, `runtimeProperties` or `sourceTiming`), and 6–9 for the features listed below. It never writes 2, 3 or 4. `easingCurve`, `easingPresetID`, the bend fields and custom channels fit version 1. These are sidecar features and schema generations, independent of the app's marketing version.

| `format_version` | What a reader needs to recognise |
| --- | --- |
| 1 | Ordinary numeric clips, keys, markers and clip assignments. Optional fields can occur even on older documents. |
| 2–3 | Read exactly like version 1. Before version 4, composition entries are clip assignments. |
| 4 | Composition also permits entries with `kind:"runtime"`: `element_id`, `actor_id`, optional `program_id`, `start_time` (default 0), `playback_speed` (default 1) and optional `local_limit`. Actors may have entry programs. Numeric clip assignments have no `kind` field. |
| 5 | Every extended field listed above. Imported source-node context and source animators require at least version 5 and can affect evaluation. Preserve the runtime and clip source metadata together. |
| 6 | Actors can carry recorded execution input. Keyframes alone cannot reproduce this playback. |
| 7 | A clip can identify an explicit `inverseKinematicsSolverProfile`: `voxelmax-damped-local-ik-e47-v1` or `voxelmax-analytic-limb-ik-main-v1`. Changing the solver can change the pose even with identical key times and targets. |
| 8 | IK keys can carry `limbShape` with joint `rotations` and optional `lengths` and `pins`. |
| 9 | The shape may additionally store `captureResidual`. Keep this vector with the captured shape. |

Optional key fields `placedBend`, `heldBend` and `inheritsBendPath` preserve authoring decisions. Imported clips can also have `runtimeProperties`, `sourceTiming`, per-axis value/post expressions and a source payload. This document specifies numeric exchange and identifies extended data to carry through. A runtime evaluator additionally needs the source dialect, actor programs, resource bindings and input history.

**Safe editing.** Treat expressions as data. When the enclosing version, nested runtime version, source context or solver profile is unsupported, preserve the original sidecar bytes and decline edits that would invalidate its node IDs. Apply the same rule to malformed or ambiguous data. Copying only the known keys into a new JSON object can silently discard a rig or imported controller.

## Playback

- Key times are in seconds. `frameRate` is used for snapping and display and is clamped to 1–120.
- A clip lasts `duration` or until its latest key or marker, whichever is later.
- `once` and `hold` both play to the end and hold the final pose. `loop` repeats; a time that is an exact multiple of the duration shows the end pose.
- A track belongs to its nearest ancestor (or itself) that has a `scene_composition` entry or is a runtime actor's root; without one, to its topmost ancestor group. Two assigned clips that reach the same node are an error.

## How Voxel Max reads a sidecar

Voxel Max accepts `format_version` 1 to 9. A file whose declared version is lower than a feature it uses from versions 6–9 is invalid.

The app reads the file whole or not at all. If anything in it is invalid — malformed JSON, a missing required field, an unknown enum value, a duplicate ID, a `clip_id` that names no clip, a marker colour outside 0–7, a zero quaternion, an unknown solver profile, a nested `runtime.version` other than 1 or 2, or a version outside 1–9 — the scene still opens, but its animation does not play, editing animation is refused, and the app saves the original sidecar bytes back unchanged.

In a valid file, Voxel Max ignores keys it does not know and drops them the next time the scene is saved, because it writes the sidecar from its own model. Custom channel names and their keys survive. Do not rely on extra keys to carry your own data through Voxel Max.
