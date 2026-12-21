# Dialogue log

**Built 2026-12-21 (branch `dialogue-log`)**: runtime/src/dialogue_log.c (the lines), overlay.cpp
`draw_dlog` (the page), config/code_patches.txt `dialogue_log` (the two hooks). The owner's choices:
Triangle opens it during a conversation, the Jukebox's see-through window, the last 200 lines with a
divider per scene, questions left out, the game's line hidden behind it (a third patch, f_00265f50),
the settings menu (F1) over it. The notes below are the study it was built from.

Dividers: a scene's script (/dmap/script/*.rtb) loads once per scene; the town and Twilight's
Rest share one script (at02.rtb), so conversations with different people there have no divider
between them.

The owner's idea (2026-12-21): a history of the conversation so far, each line with who said
it, that the player can open during a dialogue scene. Not for 1.0. This file holds what was
found about how the game plays a conversation, and a plan.

## How a conversation plays out (found 2026-12-21, recording 3)

Studied on rec3_newgame_dialogue (New Game, the first story scene: Thage and the white-haired
boy in the street, 33 lines) with a Diag run (`EP_BREAK`), screenshots, and the scene's files.

**The files.** Each story scene loads two files when it starts:
- `/dmap/script/<scene>.rtb` (here ft_01.rtb, 50 KB): the scene's script, compiled bytecode
  of the game's own script language (commands like `print`, `msg_close`, `emotion`, `bs003.display`
  for portraits, `fs_play` for voices; identifiers stored as hashes, not plain text);
- `/system/us/<scene>.db` (here ft_01.db, 2.3 KB): the scene's English lines. Layout: one count
  byte (68 lines), then per line a 4-byte ID, one length byte (text plus its 0), the text in
  ASCII (`\n` for a line break), sorted by ID (the script asks for a line by its ID).

`/system/us/name.db` (loaded at start) has the same layout and holds 105 character names
(Dahlia Queen, Ranunculus, Thage, ...). Line IDs do not appear as plain bytes in the .rtb, so
reading a scene's order offline would need the script format: not needed for the log.

**The call that shows a line.** `f_00265898(message, name, text)`, called from the script's
print command (call stack: f_00267708 <- f_0024b490 <- ... f_00218638 <- the conversation
loop f_00268ef8; the same chain as the dialogue box fix, HISTORY "Grey conversation text"):
- `a0` the message box object (0x00632830 here; it keeps its own copies of name and text);
- `a1` the speaker's name as shown in the box's name plate, a C string ("???" before a
  character is introduced, then "Thage"): a 16-byte slot in a table at 0x0075917c;
- `a2` the line's text, a C string, already English, with its `\n`.
One call per line shown: 33 calls for the 33 lines of the recording. A voice clip starts on
the same frame (ezmidi log: `/sound/VOICE/en/v_01.ags` at an offset per line). The same
function also sets the 20-frame wait the Faster conversations patch shortened (HISTORY
"Faster conversations").

So the port does not need to read the script or the .db files: a hook on f_00265898 sees
each line with its speaker, exactly as the player sees them.

**Other scenes (2026-12-21, Diag runs with `EP_BREAK=00265898 EP_BREAK_TRACE=1
EP_BREAK_STRINGS=1`, which prints each line with its speaker):**
- rec4 (Twilight's Rest, a refugee's page): 9 lines, Elizabeth and Thage, called from the
  story script's print (return address 0x0024b614), as in rec3.
- rec9 (Duphaston in town): 27 lines, Duphaston and Koona; boxes of up to three lines come in
  one call (`\n` between them), so one call is one box.
- rec0 (prologue battle): the wolf's tutorial offer. Its lines (Raki, Thage) come through the
  same function from another caller (0x00267958, battle conversations), name and text alike.
  The question "Would you like to view the tutorial?" with Yes / No is not a line: the
  script's question command f_0024c020 (beside the print command f_0024b490) opens it once
  with f_00282e80(?, text) (a1 the question's text) and then runs each frame until the player
  answers. The answer itself was not looked at yet (likely f_0024c020's result on its last
  call, or a field of the box).

So a log can hold lines (f_00265898: name + text) and questions (f_00282e80: text; the answer
to find), in the order shown.

## Plan

1. **Collect.** A hook on entry to f_00265898 (like the existing code-patch hooks): copy the
   name and the text into a list in the port (a few hundred lines; a ring buffer). Add the
   game time and, if wanted later, the voice clip that started with it.
2. **When to clear.** Keep the lines of the current scene; clear when a new scene's script
   loads (`/dmap/script/*.rtb`), or keep the last N lines across scenes (owner's choice).
3. **Show.** A page in the port's overlay in the game's look (font, frame, scrolling by
   rows), opened by a button while a conversation is on screen; the game paused while it is
   open, as with the settings menu. Each entry: the name (as the name plate shows it) above
   its text. Opens scrolled to the newest line.
4. **Button.** One the game does not use in conversations. Cross (next line), R1+Cross (speed
   up scenes) and Select (skip battle conversations) are taken; candidates: L1, Triangle,
   or a key. The owner chooses; add it to the Controls page as a binding.

## To check before building

- Checked: story scenes, town (rec9), Twilight's Rest pages (rec4) and battle conversations
  (rec0) use f_00265898; one call is one box (up to three lines). Still to see: the tavern,
  shops, and whether questions with more than two answers use the same box.
- The answer to a question (Yes / No, or more): where to read it.
- Names that change mid-scene ("???" -> "Thage"): the log keeps what the box showed, which
  matches what the player saw.
- Where the game is safe to pause for the page (the settings menu already pauses anywhere).
- Text with formatting codes (colours, the player's name): none seen in ft_01; check a
  scene that names the player's chosen character.
