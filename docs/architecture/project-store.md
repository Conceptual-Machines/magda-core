# Project store

A versioned project keeps its document in a content-addressed store beside the `.mgd` (#3130).
An unversioned project is one plain `.mgd`, written and read exactly as before.

## Layout

```
Song/
  Song.mgd            the manifest: the slice hashes of the working tip
  Song_Media/         media, unchanged
  Song_Versions/
    objects/ab/cdef…  one gzip-compressed slice per file, named by the SHA-256 of its text
    manifests/v<n>    frozen manifests, one per version; their blobs are kept alive
    restoredFrom      the version the session was last restored from, until the next commit
```

The store sits beside `_Media`, not inside it, because Save As moves the media folder.

`ProjectSerializer::convertToStore` makes a plain `.mgd` versioned. From then on,
`saveToFile` saves through the store whenever the `_Versions` folder exists. `loadAndStage`
reads either form: a manifest is resolved into the document, then staged like any other.

## Slices

| Slice | Holds | Manifest key |
|---|---|---|
| project | the top-level fields not listed below | `project` |
| sources | the source pool | `sources` |
| master | the master track record | `masterTrack` |
| track record | one track, in track order | `tracks[]` |
| track clips | the clips on one track | `clips.<trackId>` |
| track automation | the lanes targeting one track and their clips | `automation.<trackId>` |
| plugin state | one device's `pluginState` | `{"$blob": hash}` in the record |

`magdaVersion`, `schemaVersion` and `lastModified` change on every save. They go in the
manifest's `head` and not in the project slice. The document's clips, lanes and automation
clips are split by track. The manifest's `order` keeps runs of `[trackId, count]` so that the
arrays come back in their original order. The manifest's `objects` lists every blob the tip
names, nested plugin states included, so garbage collection reads only manifests.

## Decisions

- **Stable hashing.** A slice is written in a canonical form: keys sorted at every level, on
  one line, with JUCE's number formatting. The same state always gives the same bytes and
  the same hash.
- **Plugin state** is a slice per device. A changed knob rewrites that state's blob and its
  track record, which is small, not the whole track.
- **Autosave** writes a plain scratch file, as before. The store records only deliberate
  saves, and autosave never creates blobs.
- **Atomic swap.** Blobs and the manifest are each written to a temporary file and then
  swapped in: a rename on POSIX, `ReplaceFile` on Windows (`juce::TemporaryFile`). The
  manifest is swapped only after all its blobs exist. A crash before the swap leaves the
  previous tip whole. The orphan blobs go at the next collection.
- **A write that fails**, on a full disk for example, never replaces a file: the save fails
  and the previous tip stays.
- **A project file without its folder** does not open: the `.mgd` holds only the manifest. The
  error names the folder that MAGDA looked for.
- **Version numbers** come from the file names in `manifests/`, so a version that cannot be read
  is never overwritten.
- **Garbage collection** runs after each save: a blob named by neither the tip nor a frozen
  manifest is deleted. A frozen manifest that cannot be read stops the collection, so that
  no blob is deleted.
- **Save As** to a new location writes a plain document. The history stays with the
  original.

## Versions

A version is a frozen manifest: the tip plus a `version` field with its number, message, time
and provenance (#3131). `ProjectManager::commitVersion` saves the project and then freezes the
tip. The blobs already exist from that save, so a commit writes only the small manifest. The
first commit creates the `_Versions` folder, so its save converts the project. File > Commit
Version (++cmd+alt+s++) asks for a message and commits.

`ProjectManager::restoreVersion` saves the open state. If no version holds that content, it
commits it, with `beforeRestoring` set to the version that the restore goes to. Then it makes
the chosen version the tip and reopens the project. The next commit records the version in
`restoredFrom`. There are no branches: the working session is always the tip, and history is
one numbered line.

A restore is a project open, so it clears undo history. The commit that the restore made
first is the way back.

The Versions tab in the right panel lists the versions newest first and has a message field
to commit (#3132). A pinned row shows whether the working state differs from every version.
Each row has a Restore action, which confirms first. `ProjectManagerListener::projectVersionsChanged`
fires after a commit. A restore reports through `projectOpened`.

There is no media cleanup for saved projects, so a version's media cannot be deleted from
under it. Blobs are pinned by the frozen manifests.
