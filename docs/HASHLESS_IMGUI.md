# Hashless ImGui — design notes

[Video](https://www.youtube.com/watch?v=h4GQfQmNi_4). Technical digest of the user-provided auto-transcript, not a transcription of the on-screen implementation. The speaker describes the algorithm sufficiently to reconstruct it. Exact layouts, tie breaking, ownership and animation policy are not established. No claim of novelty or that this supersedes RAD Debugger.

## 0:01–17:56 — what needs identity?

Layout and input are different problems. A click on press can be processed immediately; a click on release needs to know what owned the press, even across many frames. Conventional immediate UIs associate persistent data with a hashed path. Pushing a scope changes the seed so the same label can be reused elsewhere. Two identical sibling keys are duplicates, not accidental hash collisions. Avoiding string hashing is primarily about authoring and retaining structure, not a demonstrated performance win.

Labels work well for debug controls. Production UI often has localized string IDs, enums, icons and changing content; presentation need not be identity. Rows and columns for designer-controlled nested layout have little meaningful naming. Separately keep optional names and type labels for inspectors. A hierarchy already carries the prefix of every descendant path.

## 18:02–32:37 — two trees instead of a path table

An incrementing build index shifts when a conditional checkbox appears before Cancel. A call-site ID survives this but repeats inside helpers and loops. Global uniqueness is unnecessary: establish correspondence within matched parents. Avoid storing a vector for every entire path. Keep the previous tree; build a fresh tree in a second linear pool of substantial nodes. Store relevant prior state on nodes, not necessarily in a side table. Open/close scopes construct a tree first, then perform Clay-like automatic layout with orientations, alignment and spacing once content is known.

## 32:37–43:00 and 51:16–55:04 — simultaneous walk

Reconstruction, using indices or pointers valid only while both pools live:

```text
begin: pair the roots; push (new root, prior root, first prior child)
add(kind, local key, optional item key):
  allocate a current node under the current parent
  from that parent's cursor search prior siblings once, wrapping
  match only an unclaimed sibling of compatible kind and equal local/item keys
  hit: mark claimed; advance parent cursor to successor of hit
       inherit lifetime and selected persistent fields, not prior child links
       record old -> new and new -> old correspondence
  miss: leave parent cursor alone; initialize a fresh lifetime and state
  for a container push (node, match or none, first matched child or none)
close: identify unmatched prior children, then pop scope
finish: resolve layout; retire prior storage after outstanding reads/copies
```

If parents don't match there is no search below the old parent. Adding a checkbox between two buttons misses without consuming the second button. Removing it skips over the old checkbox; only at close do we know it wasn't reordered. Stable order gives one comparison per matched child, O(n) total. Scans for misses or adversarial reorder can cost O(k²) among k siblings. Diagnose duplicate local identities. Prior hit testing can follow the reverse link to the corresponding current node.

## 38:14–42:43 — exits

Optional exit animations: retain unmatched nodes as noninteractive ghosts, copying an entire missing subtree at the first unmatched ancestor rather than merging below it. Preserve placement information for shrinking/fading, expire on completion. Reparenting needs a separate transition policy. Unlike shallow correspondence copies, ghosts need owned text and valid image references. Never retain callbacks into unloaded FastC modules. The speaker explicitly had not implemented animations in this prototype (1:04:02).

## 43:06–51:07 and 58:31–1:03:55 — lifetime IDs and layers

A second, monotonically increasing sequence identifies one continuous appearance. Inherit it on match; never hand an old press to a recreated control even if its local key is identical. A handle can be used away from the construction site without storing a node pointer or querying only the last item. Check liveness against the current tree. Focus, capture, hover, selected and prior intersections can be integer comparisons. Separate layout and lifetime management from application input routing (including exclusion, popups, keyboard and custom game/viewport interactions), and both from widget convenience functions. A complex viewport can be just one layout node. Useful across 2D and 3D/VR UIs.

## 55:04–58:31 and 1:04:48–1:14:34 — authoring and performance

- Auto keys: file plus line, or `__COUNTER__` for multiple expressions per line. The proposed low 32 bits of a file literal pointer combined with a counter are not portable or stable through ASLR and module replacement. Even counters shift on edits. Return addresses distinguish helper callers but inlining, recursion, optimizers and WASM make them unreliable. Desired language feature: stable logical compile-time caller location independent of debug/release. Use wrapper macros forwarding IDs to explicit functions, with manual overrides, designated initializers or setters.
- Loops require extra item identity. Preserve index/order separately for transitions and stacking. In a sortable ManagerC view use a stable file ID for identity and row number for order, not vice versa.
- Speaker reports roughly 10k elements as a useful test scale, not a guarantee. Profile glyph measurement and text layout, cache repeated measurements, exploit monospace where appropriate. Compare fat contiguous nodes with splitting hot/cold fields or structure-of-arrays before optimizing.

## FastC decision still open

[RAD Debugger UI](https://github.com/EpicGamesExt/raddebugger/blob/master/src/ui/ui_core.c) uses seeded key hashes, cached boxes and key-based navigation. Hashing and lifetime IDs are independent choices. Compare current keys, keys plus lifetime handles, and paired trees. Test stable frames, conditional insertion, same-label siblings, large reversed and virtualized lists, focus after disappearance, reparenting, reload and rewind. Measure comparisons, bytes copied, text costs and frame latency. Persistent selection belongs to the application model, not a transient row. Don't infer Ryan Fleury's retrospective preferences from source alone.
