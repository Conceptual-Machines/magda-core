# Project Versions

A version is a saved state of the project that you can return to. Commit a version before you try a different arrangement, for example. To commit is to save the project and add its state to the list of versions.

**File > Save Project** saves the project, but does not add a version. MAGDA adds a version only when you commit one, or before it restores one.

## Commit a version

Save the project one time before you commit its first version.

1. Select **File > Commit Version…** (++cmd+alt+s++ on macOS, ++ctrl+alt+s++ on Windows and Linux).
2. Type a description of the version. You can leave it empty.
3. Click **Commit**.

You can also commit from the **Versions** tab. Type in **Describe this version**, then press ++return++ or click **Commit**.

## The Versions tab

The **Versions** tab is in the right panel. It lists the versions of the project, with the newest version first. Each version has a number (**v1**, **v2**, **v3**), a description and the time of the commit.

The **Working state** row above the list compares the open project with the versions:

| Text | Meaning |
|------|---------|
| **No versions yet** | The project has no versions |
| **Same as v3** | The project is saved and is the same as version 3 |
| **Uncommitted changes since v3** | The project has changes that are not in a version |

## Restore a version

A restore opens the project as it was in the version that you select. MAGDA saves the current state first. If no version contains that state, MAGDA also commits it as a new version.

!!! warning
    Before you restore, make sure that you do not need the undo history. A restore clears it.

1. In the **Versions** tab, move the mouse over the version.
2. Click **Restore**.
3. Read the message, then click **Restore** again.

The version that MAGDA commits before a restore has the description **Before restoring v2**, where 2 is the number of the version that you restored. To cancel the restore, restore that version.

All the versions stay in the list after a restore. The next version that you commit gets the next number, and shows the version that you restored (**from v2**).

## The project folder

The first commit creates a folder named `<name>_Versions` next to the project file. For a project named Song, the project folder contains:

```
Song/
  Song.mgd          the project file
  Song_Media/       recordings, renders and collected audio
  Song_Versions/    the project data and the versions
```

!!! warning
    Keep the `_Versions` folder next to the project file, and do not change its contents. After the first commit, the project file does not open without this folder.

- **To move, copy or back up the project**, use the whole project folder.
- **To rename the project file**, rename the `_Versions` folder also. For `NewSong.mgd`, the folder name must be `NewSong_Versions`.

If the folder is missing, MAGDA shows a message with the folder name that it looked for. Put the folder back next to the project file, or correct its name, then open the project again.

### Audio files

A version does not contain copies of the audio files. All the versions use the same files, in the media folder or in their original location. If you delete an audio file, it is missing from each version that uses it.

## Versions and Save As

**File > Save Project As…** starts a new project without versions. The versions stay with the original project.

MAGDA copies the files of the media folder to the new project. The original project keeps its own files, so you can still open it and restore its versions.
