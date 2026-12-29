# What a tap starts: presentation.json

A scene may hold an optional UTF-8 JSON file named `presentation.json` beside `scene.json` and `animations.vmaxa`. It says what starts what while the scene is shown, for example that a tap on a bell rings it. The scene is complete without it: `animations.vmaxa` is the same with and without this file. The form follows Apple's behaviors for USDZ, so that one scene can react to taps on the web, in the app and in AR.

An example, shortened:

```json
{
  "format_version": 1,
  "clips": [
    {
      "id": "C1B0D9E2-7F43-4E0D-8B1E-2A6F5C3D7E84", "name": "Ring", "duration": 2, "frameRate": 30, "loopMode": "once", "markers": [],
      "tracks": []
    }
  ],
  "resources": {
    "7e0be79cf8f00c40": {"kind": "sound", "identifier": "7e0be79cf8f00c40", "mediaType": "audio/mp4", "bytes": "…", "sha256": "…"}
  },
  "behaviors": [
    {
      "id": "03FD2C54-6E0B-4C55-9E0C-6B1D0B7C2A11",
      "trigger": {"type": "tap", "element_id": "8A7E2F1C-1B7B-4B52-9C0A-5D2F3E9A4C60"},
      "actions": [
        {"type": "start_animation", "clip_id": "C1B0D9E2-7F43-4E0D-8B1E-2A6F5C3D7E84"},
        {"type": "play_sound", "sound": "7e0be79cf8f00c40", "time": 0.35, "volume": 1}
      ]
    }
  ]
}
```

| Record | Fields |
| --- | --- |
| File | Integer `format_version`; array `clips`, as in `animations.vmaxa`; object `resources`, the recordings by their identifier; array `behaviors`. Each of the three may be omitted when empty. |
| Recording | `kind` `sound`; `identifier`, unique in the file; `mediaType`; `bytes` in base64; `sha256` of those bytes as lower-case hex. The same form as in `runtime.resources` of `animations.vmaxa`. |
| Behavior | UUID `id`; one `trigger`; array `actions`, all started together. |
| Trigger `tap` | `element_id`, the object or group that is tapped, with everything under it. |
| Action `start_animation` | `clip_id`, a clip in `clips`. It plays once from its start. |
| Action `play_sound` | `sound`, a recording in `resources`; `time`, seconds from the start of the behavior; `volume`, 1 is as recorded. It needs no actor. |

Version 1 has this one trigger and these two actions. Others can follow as new types without a new version.

## Clips and recordings

A clip has the form it has in `animations.vmaxa` ([animation](animation.md)), with `loopMode` `once`. It ends as it begins, and it moves groups that no other clip moves; only the `visibility` track of an object that is seen only during taps may be in several clips. So it can play beside whatever is playing, and nothing jumps when it starts or ends.

Clips and recordings stand here and not in `animations.vmaxa`, because an older reader would list, play and export them there as a part of the scene. A recording that the scene's own animation uses too stands in both files.

The clip has no sounds of its own. They belong to the behavior.

An object that is seen only during a tap carries `h` itself, and every clip that shows it has a `visibility` track on that object that is `true` from 0 s. When no clip that shows it plays, `h` holds again.

## Rules

1. A reader that does not know the file opens and plays the scene as before.
2. Ignore unknown keys and lists, and keep them when you write the file again. Leave out a behavior whose trigger has an unknown type, and an action with an unknown type; the behavior's other actions still play.
3. Ignore a behavior whose element or clip is gone; a writer may drop it when it writes the scene anew. When ids of elements, clips or recordings change, for example because one scene is put into another, change them here too.
4. `format_version` rises only if an older reader would show something wrong. A reader that meets a higher number plays the scene without the file and carries it through unchanged.
5. If a tapped element lies in another tapped element, the inner one answers. A tap while the behavior's clip still plays does nothing.

voxelmax.com writes this file into its `.vmax` downloads since 29 December 2026. Voxel Max 1.5.59 opens and plays a scene that holds it, does not react to taps, and leaves them out of its exports and of the gallery's Compress action. It kept the file when it saved a changed scene in place.

## In USDZ

| Here | In a USDZ file ([Apple's list](https://developer.apple.com/documentation/usd/actions-and-triggers)) |
| --- | --- |
| Behavior | `Preliminary_Behavior` |
| Trigger `tap` | `TapGestureTrigger` |
| Action `start_animation` | `StartAnimationAction` for the clip's stretch of the timeline |
| Action `play_sound` | `AudioAction`, after a `WaitAction` if it starts later |
| A tap while the clip still plays does nothing | `multiplePerformOperation = "ignore"` |

Apple calls these schemas preliminary. Write a USDZ file from the scene, and never read it back as the scene's source.
