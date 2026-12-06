# Animation files

A scene keeps motion in an optional UTF-8 JSON file named `animations.vmaxa`, alongside `scene.json`. Geometry, rest transforms, parenting and the IK rig belong to the scene. The sidecar targets those scene nodes by UUID. Renaming a node leaves its animation intact. If you mint new node IDs when copying a scene, remap the tracks and the composition together.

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
| Library | Integer `format_version`, array `clips`, optional array `scene_composition`, optional `runtime`. The sidecar version is independent of the integer `v` in `scene.json`. |
| Clip | UUID `id`, string `name`, number `duration` in seconds, number `frameRate` (24 in the example), `loopMode` (`once`, `hold`, `loop`), arrays `tracks` and `markers`. Emit empty arrays when appropriate. |
| Track | UUID `id`, scene node UUID `targetID`, string `channel`, array `keyframes`. Optional `rotationInterpolation` and `samplingConvention` carry special rotation/import behavior. |
| Key | UUID `id`, numeric `time` in seconds, tagged `value`, string `interpolation`. Keep times finite, in ascending order and distinct on each track. Use a unique key ID within its track. |
| Marker | UUID `id`, time in seconds, string `name`, integer `color`. Values 0–7 mean blue, green, yellow, orange, red, purple, pink and gray, respectively. |
| Clip assignment | UUIDs `element_id` and `clip_id`. Optional `start_time` defaults to 0 seconds, `playback_speed` to 1. Omit `repeat_count` to follow the clip, use 0 to repeat continuously or a positive integer for that many cycles. Assign a root once. |

### Channels and units

| Channel | Tagged value | Meaning |
| --- | --- | --- |
| `position` | `{"kind":"vector3","vector3":{"x":0,"y":0,"z":3}}` | Add the parent-local offset, in voxels, to the rest transform. |
| `rotation` | `vector3` | Parent-local Euler **degrees** relative to rest. Scene rest rotation `t_r` uses axis-angle **radians**. Quaternion tracks can carry `{"kind":"quaternion","quaternion":{"x":0,"y":0,"z":0,"w":1}}` with `rotationInterpolation:"quaternion"`. |
| `scale` | `vector3` | Multiply the rest scale per axis. Identity is (1,1,1). |
| `visibility` | `{"kind":"boolean","boolean":true}` | Absolute visible state. Hold the Boolean until the next key. |
| `ikTarget` | `vector3` | An absolute IK goal for the designated rig node. Evaluating it requires the scene hierarchy, the limb configuration and a compatible solver. |

The value union also accepts `{"kind":"scalar","scalar":0.5}`. A value's kind must suit its channel. Preserve custom channel names and data, including `ikBend`, when your reader doesn't evaluate them.

### Sampling a segment

A plain numeric key chooses `step`, `linear`, `catmullrom` or `bezier`. New smooth keys use `catmullrom`. An exact key time selects that key's value. An optional `postValue` supplies the outgoing value after that instant. A stepped lower key holds its outgoing value until the upper key; a plain linear segment interpolates to the upper value. Smooth interpolation also uses neighbouring keys. Imported curves may carry different incoming and outgoing values.

An `easingCurve` on the lower key stores four normalized controls `x1,y1,x2,y2`, for example `{"x1":0.42,"y1":0,"x2":0.58,"y2":1}`. This curve remaps time on the segment. A linked `easingPresetID` is a UUID. The Bezier value handles `bezierLeft` and `bezierRight` are separate: each contains `timeOffset` and `valueOffset` vectors, one component per axis. Preserve `samplingConvention:"blockbench"` when present. Rendering all these curves with ordinary linear interpolation changes the motion.

### IK, imported animations and compatibility

A numeric authoring tool can write version 1 for the Beacon example. Choose the lowest version that represents everything in a document. These are sidecar features and schema generations, independent of the app's marketing version.

| `format_version` | What a reader needs to recognise |
| --- | --- |
| 1 | Ordinary numeric clips, keys, markers and clip assignments. Optional fields can occur even on older documents. |
| 2–3 | Earlier library/runtime encodings. Before version 4, composition entries are clip assignments. Preserve runtime payloads when moving a clip between files. |
| 4 | Composition also permits entries with `kind:"runtime"`. These reference actors and may reference an entry program. Numeric clip assignments have no `kind` field. |
| 5 | Imported source-node context and source animators can affect evaluation. Preserve the runtime and clip source metadata together. |
| 6 | Actors can carry recorded execution input. Keyframes alone cannot reproduce this playback. |
| 7 | A clip can identify an explicit `inverseKinematicsSolverProfile`. Changing the solver can change the pose even with identical key times and targets. |
| 8 | IK keys can carry `limbShape` with joint `rotations` and optional `lengths` and `pins`. |
| 9 | The shape may additionally store `captureResidual`. Keep this vector with the captured shape. |

Optional key fields `placedBend`, `heldBend` and `inheritsBendPath` preserve authoring decisions. Imported clips can also have `runtimeProperties`, `sourceTiming`, per-axis value/post expressions and a source payload. This document specifies numeric exchange and identifies extended data to carry through. A runtime evaluator additionally needs the source dialect, actor programs, resource bindings and input history.

**Safe editing.** Treat expressions as data. When the enclosing version, nested runtime version, source context or solver profile is unsupported, preserve the original sidecar bytes and decline edits that would invalidate its node IDs. Apply the same rule to malformed or ambiguous data. Copying only the known keys into a new JSON object can silently discard a rig or imported controller.
