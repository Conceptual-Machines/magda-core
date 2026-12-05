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
    manifests/        frozen manifests; their blobs are kept alive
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
- **Garbage collection** runs after each save: a blob named by neither the tip nor a frozen
  manifest is deleted. A frozen manifest that cannot be read stops the collection, so that
  no blob is deleted.
- **Save As** to a new location writes a plain document. The history stays with the
  original.
