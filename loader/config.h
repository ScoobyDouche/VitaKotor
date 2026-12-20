/* config.h -- compile-time constants for the KOTOR Vita loader */

#ifndef __CONFIG_H__
#define __CONFIG_H__

// Where the game's writable data / logs live
#define DATA_PATH        "ux0:data/kotor"
#define LOG_PATH         DATA_PATH "/log.txt"

// The Android shared objects we so-load (copied out of the APK by the user)
#define SO_PATH          DATA_PATH "/libKOTOR.so"
#define ANDROID_PORT_SO  DATA_PATH "/libandroid_port.so"
// Compression libs the game/companion NEED (mz_zip_reader_* / LzmaUncompress).
// Loaded before the companion so those imports resolve cross-module.
#define MINIZ_SO         DATA_PATH "/libminiz.so"
#define LZMA_SO          DATA_PATH "/libLzmaLib.so"

// OBB game-data archives (ZIPs read by the companion's ObbFile/miniz). The user
// copies main.<v>.com.aspyr.swkotor.obb / patch.<v>...obb here, renamed. The
// game normally mounts these via Java; we drive mountObb/mountPatchObb instead.
#define OBB_MAIN_PATH    DATA_PATH "/main.obb"
#define OBB_PATCH_PATH   DATA_PATH "/patch.obb"

// Base addresses the modules are mapped at (distinct so they don't overlap).
#define LOAD_ADDRESS              0x98000000  // libKOTOR.so (main, ~6 MB)
#define ANDROID_PORT_LOAD_ADDRESS 0x90000000  // libandroid_port.so (~900 KB)
// In the proven-good high-user range (0x8Cxxxxxx collides with the 192MB heap);
// slot both between libandroid_port (0x90000000) and libKOTOR (0x98000000).
#define MINIZ_LOAD_ADDRESS        0x92000000  // libminiz.so (~63 KB)
#define LZMA_LOAD_ADDRESS         0x94000000  // libLzmaLib.so (~22 KB)

// Font metrics (.txi) injection. Aspyr ships the override font TGAs without their
// companion .txi glyph metrics, so CAurFontInfo never populates -> fontInfo stays
// NULL -> every GUI text path null-derefs (WrapStrings, Draw, GetIdealPixelHeight).
// That is what makes the menu render with no text.
//
// We serve VPK-bundled .txi files, but the DELIVERY SHAPE matters. AurResGet has two
// exits that build the same 28-byte object with different layouts, and
// AurResGetNextLine dispatches on [+0]:
//
//   OBB hit  (+0x40e3dc): [+0]=0      [+12]=data [+16]=size [+20]=8192   *size=len
//   fallback (+0x40e4d0): [+0]=RWops* [+12]=0    [+16]=0    [+20]=500000 *size=1
//
//   [+0]==0 -> in-memory scanner, bounds-checked against [+16] (+0x40e8ca)
//   [+0]!=0 -> streaming scanner (+0x40e920), UNBOUNDED
//
// Merely enabling the loose-file fallback (flag=0) lands on the streaming scanner,
// which after the first line resumes at index bytes_read+1 inside a 500 KB buffer
// holding ~11 KB of file and walks uninitialised heap hunting CR/LF -> DATA_ABORT
// during engine init (log41 died at GL call #62 vs 4000+ in log36-40). So instead we
// let the game build AND REGISTER the fallback object, then convert it in place to
// the memory-backed shape. See AurResGet_hook in main.c.
#define FONT_TXI_MEMORY_INJECT 1

// Screen geometry
#define SCREEN_W         960
#define SCREEN_H         544

// Heap / memory budgets (MB). 192 MB fits within the extended-memory partition
// granted by ATTRIBUTE2=12 (see CMakeLists.txt). Requesting more (e.g. 256)
// without that grant makes the CRT heap init fail -> crash in _sbrk_r before main.
#define MEMORY_NEWLIB_MB          160
// RAM vitaGL must LEAVE UNCLAIMED. It takes everything else at vglInitExtended,
// which runs before the game does, so anything we mean to allocate later has to
// be inside this number or it will not be there. It was 16 MB when newlib held
// 192; newlib now holds 160 and bigalloc wants the difference, so this is
// 16 + BIGALLOC. Leave the two in step: shrinking newlib without raising this
// just hands the difference to vitaGL and the pool finds nothing.
//
// 48 -> 80 because vitaGL was not using it. Across log170-172 its RAM heap was
// 122 MB and its free figure never once fell below 73.8 MB -- it holds about
// 48 MB of a 122 MB claim, all session, in every session. Taking 32 MB of that
// leaves it ~42 MB of headroom against a working set it has never exceeded,
// and the pool commits segments lazily, so if the extra is never needed it
// simply stays unclaimed instead of sitting idle inside vitaGL.
#define MEMORY_VITAGL_THRESHOLD_MB 80

// Big-allocation pool (bigalloc.c). Everything at or above BIGALLOC_MIN_BYTES is
// served from segments of our own instead of newlib's arena, because mixing
// megabyte blocks with the game's thousands of small long-lived objects is what
// shreds the heap: log145 watched the largest servable block halve every ~150 s
// -- 32 MB down to 512 KB -- while 46 MB stayed free the whole time.
//
// The threshold is 256 KB, not 512 KB, because log142's fatal request was
// 286 KB. Traffic at that size is light (1458 in a 34-minute session), so the
// pool's best-fit walk costs nothing.
//
// This budget is TAKEN FROM newlib, not added: vitaGL claims everything except
// MEMORY_VITAGL_THRESHOLD_MB, so there is nothing spare.
//
// 32 -> 64 MB, and the [big] line is what says so. Peak live was 30, 31 and
// 31 MB in log170, log171 and log172 -- the pool ran pinned against a 32 MB
// ceiling for whole sessions, which means "peak 31" is the ceiling reporting
// itself rather than a measurement of demand. What it turned away went to
// newlib instead: 237, 622 and 648 fallbacks, of up to 4.3 MB each, mixed in
// among the game's thousands of small long-lived objects. That is precisely
// the mixing this pool exists to prevent, and log171 shows where it ends --
// operator new failing on 1 MB with 46.8 MB free and a largest servable block
// of 512 KB, bad_alloc, uncaught, dead.
//
// Segments are committed on demand, so this is a ceiling and not a reservation.
// The fallback line now carries total bytes and worst single request, which is
// what will say whether 64 is enough or still short.
#define BIGALLOC_MIN_BYTES (256u * 1024u)
#define BIGALLOC_SEG_MB    8
#define BIGALLOC_MAX_SEGS  8

// Multisampling. We shipped SCE_GXM_MULTISAMPLE_4X, which makes the GPU shade
// and resolve 4x the fragments at 960x544 -- on a Vita that is a luxury, and it
// costs most in exactly the geometry-heavy scenes that stutter (log118: slow
// windows averaged 30737 drawElements vs 7400 in fast ones).
//   SCE_GXM_MULTISAMPLE_NONE  fastest, aliased edges
//   SCE_GXM_MULTISAMPLE_2X    middle ground
//   SCE_GXM_MULTISAMPLE_4X    original, prettiest, slowest
#define GL_MSAA_MODE SCE_GXM_MULTISAMPLE_NONE

// ---- CPU cores ---------------------------------------------------------------
// The game thread (SDL_main and every GL call) is the frame-time bottleneck and
// cannot be split. With pinning on it gets core 0 to itself; the game's worker
// threads alternate between cores 2 and 1, the audio mixer sits on core 1, and
// the log writer, sound loader, watchdog and vitaGL's garbage collector share
// core 2. 0 leaves every thread on the kernel's default placement, which is
// what v0.4.0 and earlier did. See threads.h.
#define THREAD_PINNING 1

// The audio mixer's priority. It sleeps in sceAudioOutOutput nearly all the
// time, so ranking it above the game's workers (which now share its core)
// costs them almost nothing and keeps a busy worker from making it underrun.
// If the kernel refuses this value the mixer falls back to the default.
#define AUDIO_MIXER_PRIORITY 0x100000F0

// ---- Archive mount speed & feedback ----------------------------------------
// Mounting main.obb reads a ~46-byte local header at each of ~16k entries,
// scattered across 1.75 GB. Measured from the real archive: mean gap between
// consecutive headers 107 KB, median 38 KB. Read-ahead was tried and DISPROVED
// (log122): a 32 KB block buffer moved 373 MB to eliminate 30% of the reads and
// made the mount slower, 95s -> 103s. Sparse access defeats prefetching.
//
// What works instead is that the mount reads the same bytes every boot, so we
// record them once and replay them from a small file afterwards. See
// obb_index.h. First boot is unchanged; later boots should skip the scattered
// reads. Delete ux0:data/kotor/main.obb.idx to force a re-record.
#define OBB_INDEX_CACHE      1
#define OBB_INDEX_BUDGET_KB  4096   // cap on recorded bytes (~735 KB expected)
#define OBB_INDEX_MAX_RANGE  4096   // ignore reads bigger than this: asset data,
                                    // not metadata, and it would bloat the cache

// Progress bar for startup. The game draws NOTHING until its first draw call --
// log124 measured that at 69.3s, later even than the "Main Menu" analytics
// string at 56.1s -- so without this the console looks hung for over a minute.
// The bar spans loader start to that first draw, estimating from how long the
// previous boot took (saved in ux0:data/kotor/startup.tim). Warm and cold
// archive-cache timings are tracked separately; they differ by about a minute.
#define LOADSCREEN_ENABLE         1
#define LOADSCREEN_REDRAW_MS      100
#define LOADSCREEN_DEFAULT_WARM_S 70    // first-ever run with a built .idx cache
#define LOADSCREEN_DEFAULT_COLD_S 135   // first-ever run, building the cache

// Dress the boot screen in the game's own loading-screen art instead of a bare
// bar. The background comes from a load_*.tga inside patch.obb, which is a
// plain STORED zip entry and so readable before mount_obbs() runs. Set to 0 to
// go back to the untextured bar: the art path touches GL state (a texture, the
// fixed-function matrices) that the scissor-and-clear bar never did, so it is
// the first thing to rule out if a boot regresses.
#define LOADSCREEN_ART            1

// After the game issues its first GL (~4 s into a warm boot) the art can no
// longer be redrawn, and a still picture for the remaining ~20 s looked like a
// hang. With this on, the bar alone keeps filling: scissor+clear over the art
// already sitting in every display buffer, with the game's scissor and clear
// state put back and nothing drawn while one of its framebuffers is bound.
// Set to 0 to go back to the still frame.
#define LOADSCREEN_BAR_AFTER_FREEZE 1

// Bar geometry in the ART's own pixels, not loadscreen.gui's.
//
// The first attempt used PB_PROGRESS's extent from loadscreen.gui (LEFT 380,
// WIDTH 262 in its 1024x768 space) and sat visibly too wide. The groove the bar
// belongs in is painted into the load_*.tga itself, and measuring the two
// bright edge posts across all 97 of them puts it at x 437..586 -- 149 wide,
// not 262. Same centre, which is why it looked close but overhung by about 30
// pixels each side. Since we stretch the art over the whole framebuffer, the
// bar has to be anchored to the art, or the two cannot stay registered.
//
// Vertically the two sources agree, so this keeps loadscreen.gui's TOP 446 and
// HEIGHT 35 converted into art rows (x512/768).
#define ART_W                     1024
#define ART_H                     512
#define ART_BAR_X                 437
#define ART_BAR_W                 149
#define ART_BAR_Y                 297
#define ART_BAR_H                 23

// The rest of the screen, also in art pixels. loadscreen.gui's extents were the
// starting point but its horizontal figures do not survive the stretch (see the
// bar above), so these were set by composing the real assets against a capture
// of the game's own screen until they matched.
//
// The logo is width-anchored and sits on ART_LOGO_BOTTOM, which is just clear of
// the picture inset the art starts at row 164. Its file carries wide
// transparent margins, so the drawn quad uses the opaque bounding box.
#define ART_LOGO_W                300
#define ART_LOGO_BOTTOM           156
#define ART_LOAD_CX               517   // "LOADING", centred (LBL_LOADING)
#define ART_LOAD_Y                326
#define ART_HINT_CX               513   // the rotating line (LBL_HINT)
#define ART_HINT_Y                352
#define ART_HINT_W                590   // narrower than LBL_HINT's 748: matches
                                        // where the game's own screen wraps

// Seconds each line stays up. The screen freezes when the game takes over, at
// about 18s of a warm boot, so this is what decides how many are ever seen.
#define LOADSCREEN_HINT_SECONDS   6

// Assets read at boot. The .txi ships in the VPK for the game's own use; the
// atlas and the logo come out of patch.obb.
#define FONT_TXI_PATH             "app0:fonts/dialogfont16x16b.txi"
#define FONT_TGA_ENTRY            "override/dialogfont16x16b.tga"
#define LOGO_TGA_ENTRY            "override/and_main_logo.tga"

// The game's own word for "Loading", which the boot screen shows in place of a
// translation this port would otherwise have had to invent. Verified against
// every table that ships in main.obb: 42493 is "Loading" in dialog.tlk,
// "Chargement en cours" in dialogfr, "Caricamento" in dialogit, "Ladt" (with
// the umlaut) in dialogde and "Cargando" in dialoges. The font atlas is a full
// 256-glyph CP1252 set, so the accented spellings draw correctly.
#define LOADING_STRREF            42493

// ---- boot-time language picker (see langsel.h) ------------------------------
//
// The language is bound at startup and the game's own menus are its data, so
// the only place to ask is before the game runs. The picker draws with the same
// font the boot screen uses, in the window after vitaGL comes up and before
// loadscreen_begin() starts its clock.
//
// Set to 0 to go back to swkotor.ini being the only way to choose: the picker
// is the first thing to rule out if a boot regresses before the bar appears.
#define LANGSEL_ENABLE            1

// Give up and boot when the pad has not moved at all for this long. This is the
// safety net, not a convenience: on a first run the picker is between the user
// and the game, so it must never be possible for a pad that is not reaching us
// to leave the console sitting on this screen forever.
#define LANGSEL_IDLE_TIMEOUT_S    60

// How often the L watcher peeks at the pad while the screen is still black.
// This is what makes "hold L while the game starts" mean the whole of startup
// instead of one unannounced instant: 20ms is far below the shortest deliberate
// press, and the thread sleeps through the rest of it.
#define LANGSEL_WATCH_MS          20

// Layout, in screen pixels (960x544), top-down like the font's own y argument.
// Five rows of 16px glyphs at scale 2 leave room for a title above and two
// lines of instructions below without anything needing to scroll.
#define LANGSEL_TITLE_Y           70
#define LANGSEL_TITLE_SCALE       2.0f
#define LANGSEL_ROWS_Y            160
#define LANGSEL_ROW_STEP          52
#define LANGSEL_ROW_SCALE         2.0f
#define LANGSEL_HL_W              420   // wider than the longest name, so the
#define LANGSEL_HL_H              44    // highlight reads as a row, not a label
#define LANGSEL_HL_PAD            6
#define LANGSEL_HINT_Y            452
// Fan translations (translation.h) add rows past the five languages; beyond
// this many the list scrolls, with "..." marking more above or below. The
// lower marker sits in the slot after the last visible row.
#define LANGSEL_VISIBLE_ROWS      5
#define LANGSEL_MORE_UP_Y         124
#define LANGSEL_FOOTER_Y          486

// Per-call GL trace budget. Every traced call is one sceIoWrite to the memory
// card, and log125/126 measured what that costs: gaps after a log line sit at a
// flat ~8-11ms floor regardless of WHICH line it was, and the two slowest gaps
// mod 64 are residues 0 and 1 in both runs -- exactly log.c's close/reopen
// boundary. So the logger, not the engine, sets the pace. Before the first draw
// (70.3s) both runs wrote ~4-5.4k lines, ~60% of startup, of which the per-call
// GL trace alone was 1958 lines / 21.0s (log125) and 3148 / 24.7s (log126).
// The budget is never exhausted before the menu, so a shipping build pays all of
// it. 0 disables the trace (GLLOG still ticks the loadscreen and emits one
// "silenced" line); raise it to 4000 to get the bring-up trace back.
#define GL_TRACE_LIMIT 0

// Diagnostic probe logging. The probes are how every bug in this port has been
// found, and they are also what fills the card: in log162, twelve periodic tags
// accounted for about 85% of 17,599 lines across 28 minutes, and that write
// traffic lands on exactly the loading and combat bursts that stutter.
//
// SHIPPED BUILDS KEEP THIS ON. The log is how players report faults: they post
// ux0:data/kotor/log.txt and that is what makes a bug fixable by someone who
// was not holding the console. A quiet release trades away the entire support
// path to buy back some card I/O, which is a bad trade and not one to make
// again without asking.
//
// Set to 0 only to measure what the logging itself costs, or for a build made
// for one person who is chasing framerate. When it is 0, lines are dropped
// before they are even formatted -- the tag is a literal prefix of the format
// string, so the test is a few byte compares and no vsnprintf, no lock, no
// card I/O -- and anything whose format mentions a failure, an error or a
// warning is kept regardless, as is everything written in panic mode.
#define LOG_DIAGNOSTICS 1

// The no-log VPK (cmake -DKOTOR_NO_LOG=ON, see CMakeLists.txt) sets LOG_OFF=1:
// log.txt is never written, except that a CPU fault still dumps its crash
// report there. It ships NEXT TO the normal build for players who want the
// last bit of card I/O back, never instead of it -- the logged build is still
// the one a bug report needs.
#ifndef LOG_OFF
#define LOG_OFF 0
#endif

// Log write buffering. Every log line used to be its own sceIoWrite to the
// memory card, measured at 8-11ms, which put the logger on the critical path of
// both startup and frames (logs 127/128: ~3370 gameplay lines per session, ~34s
// of ~175s of frame time, 18-19%). Batch lines into one buffer instead and write
// when it fills or when LOG_FLUSH_MS has elapsed, so a burst costs one card
// write rather than hundreds while a quiet period still reaches disk promptly.
//
// The time-based flush is what bounds the risk: on a hard hang (not a CPU fault,
// which has its own path) at most LOG_FLUSH_MS of log is unwritten.
//
// Two buffers of this size: one fills while the writer thread empties the
// other (see log.c). A busy second is ~10-20 KB, so 128 KB covers a few.
//
// 2026-10-25: a write of a few KB took 4-6 s on the card many times a session,
// and twice the game thread froze for exactly that long behind it (the game
// reads its OBB from the same card). Open-append-close every second is the
// worst pattern for cheap SD cards, so write less often and keep the file open,
// closing it only every LOG_CLOSE_MS. A process exit still closes it.
#define LOG_BUFFER_KB  128
#define LOG_FLUSH_MS   5000
#define LOG_CLOSE_MS   30000

// glGet* value trace. The diagnostic value is all in init (~18 cap queries);
// steady-state values are noise, and log119 still spent 231 lines on them. The
// UNWRITTEN case stays unconditional either way -- it always signals a real
// vitaGL gap. Raise to 256 to restore the bring-up trace.
#define GLGET_TRACE_LIMIT 0

// Event-driven frame hitch trace. Timing is sampled once at swap with no
// per-draw clock calls; only frames slower than this threshold emit a line.
// Rate limiting prevents a sustained slow scene from turning logging into the
// cause of the slowdown. Set the threshold to 0 to disable individual lines;
// the existing 120-frame summary still reports average and worst frame time.
#define FRAME_HITCH_TRACE_MS   80
#define FRAME_HITCH_LOG_GAP_MS 500

// Game-side frame profile (gameprof.c): the engine's own per-frame stopwatches
// plus inclusive timers on the client/server object updates, one pair of
// [prof] lines per 120-frame window. log197 put ~60 of an 80 ms Undercity
// frame in CClientAIMaster::UpdateState; this says which part of it.
#define GAME_PROF (!LOG_OFF)
// Adds per-mesh timers (engine mesh/light code and the port's draw path) to
// the [prof] lines. Diagnostic only: ~10 timers a draw cost several ms a frame.
#define GAME_PROF_DRAW (GAME_PROF && 0)

// Count every GL call the port makes and print per-frame averages in the
// 120-frame [glc] lines. Diagnostic for the render-thread work: it says which
// calls would make the game thread wait. Costs a few us per GL call; ship 0.
#define GL_CALL_CENSUS 0

// KOTOR's Android loop turns an AI update over 33/67/100/133 ms into
// 2/4/7/11 complete GameUpdate calls before the next presentation. On Vita the
// extra no-present updates amplify one slow frame into a stutter cascade. Clear
// the selected count before the primary update so every update can present.
// Hardware A/B: first-level median window time fell from ~61 ms to ~53 ms.
#define DISABLE_ADAPTIVE_RENDER_SKIP 1

// Skip glBindTexture calls that rebind what is already bound. log120 measured
// 1.008 texture binds per draw call, so nearly all of them are redundant.
// Set to 0 if textures ever look wrong, to rule this out.
#define GL_FILTER_REDUNDANT_BINDS 1

// Issue #11, the shifting neon reflections. The engine builds a NORMALIZATION
// cube map for bump mapping (256x256 RGB, each face one flat direction colour:
// +X red, -X cyan, +Y green, -Y magenta, +Z blue, -Z yellow) and binds it where
// kotor.frag's one cube sampler expects the reflection map -- the port's bump
// maths is commented out, so nothing can use it correctly. Those six colours are
// exactly the neon armour in the screenshots. 1 = paint that cube plain silver
// once its faces are uploaded. 0 = the old behaviour.
#define GL_NORMCUBE_SUBSTITUTE 1

// Skip glUseProgram calls that re-select the program already current. vitaGL's
// glUseProgram does no GXM work but marks every uniform dirty, so a redundant
// one costs a full uniform re-upload (u_boneMatrices[51] included) on the next
// draw. The Undercity makes ~43 of these a frame across ten programs total.
// MEASURED 0% IN log151: the game alternates programs genuinely and essentially
// never re-selects the current one, so this saves nothing in practice. Kept
// because it is one comparison and correct, not because it earned its place --
// the real cost is that ~2700 GENUINE switches per window each force a full
// uniform re-upload, and that cannot be filtered away from here.
// Set to 0 if lighting or skinning ever looks stale, to rule this out.
#define GL_FILTER_REDUNDANT_PROGS 1

// Drop repeated state calls before they are queued: glActiveTexture of the
// unit already active, enabling an attribute array that is already on (or
// disabling one that is off), and glDepthMask/glColorMask/glStencilMask with
// the value already set. The census (log 2026-10-23) counts ~2700 ActiveTexture,
// ~2400 EnableVertexAttribArray and ~1000 mask calls in a 13k-call city frame.
// The [GL] per-window line reports repeatedStateDropped. 0 = queue them all.
#define GL_FILTER_REDUNDANT_STATE 1

// Render thread (gl_thread.c). The game's GL calls are queued and replayed by
// a thread on core 2, so vitaGL's per-draw work (~12 us a draw, ~550 draws a
// frame in the Upper City) leaves the game thread. Calls that return a value
// or read memory we cannot size make the game wait for the queue and run
// there instead; the [glq] line says how often. Set to 0 to put every GL call
// back on the game thread, exactly as v0.4.3 ran.
#define GL_THREAD 1
// Let the game build frame N+1 while the render thread draws and presents
// frame N (at most one frame in flight). 0 = the game waits for each frame
// to finish drawing before it presents.
#define GL_THREAD_ASYNC_SWAP 1
// Ring size, a power of two. A busy frame is ~10k calls and ~200 KB.
#define GL_THREAD_RING_KB 2048
// Queued words that trigger a hand-over to the render thread. Larger means
// fewer wake-ups, smaller means it starts sooner.
#define GL_THREAD_FLUSH_WORDS 2048
// Spin iterations before either side sleeps on its semaphore.
#define GL_THREAD_SPIN 2000
// Client-memory vertex data up to this size is copied into the ring with its
// draw; anything bigger makes the game wait for the render thread instead.
// 64 KB left one draw a frame over it in Taris (Oct 31 log, ~0.7 ms of game-
// thread drain each); a record may be up to a quarter of the ring (512 KB).
#define GL_THREAD_CLIENT_COPY_MAX (256 * 1024)
#define GL_THREAD_PRIORITY 0x100000F8
#define GL_THREAD_STACK (256 * 1024)

// Answer vitaGL's per-draw vertex-program request from a cache. vitaGL asks the
// GXM shader patcher for the program on EVERY draw (log210: ~680 a frame, 618
// distinct variants all session), and gxm_patcher.c then makes a second patcher
// call to drop the extra reference. The answer depends only on the shader and
// the vertex layout, so a repeat request is looked up here and both calls are
// skipped. Set to 0 if geometry ever spikes or vanishes, to rule this out.
#define GXMP_MEMO 1

// Pad NPOT texture widths to a multiple of 8 on upload. Added to prove the
// background-shear theory, and it did. The pad leaves the texture wider than
// the game believes, so a quad sampling u across [0,1] also covers the pad;
// it now RESAMPLES the row onto the padded width rather than extending the
// last column, so [0,1] still spans the whole picture at any size.
//
// That resample was aimed at the oversized minimap and the fog panel in the
// character screens, and it did NOT fix them -- log156 shows 81 resampled
// uploads (2x2, 4x4, 90x70, 756x106, 860x478) with both boxes unchanged on
// screen. Keep the resample anyway: it is strictly more correct than the smear
// it replaced, and the tiny gradients it was mangling were real. But the boxes
// are NOT the upload pad, so do not come back here for them. The real fix for
// the shear this exists to mask is strided texture init in vitaGL.
#define GL_NPOT_WIDTH_PAD 1

// Spatial audio. All four FMOD 3D entry points -- set3DAttributes,
// set3DMinMaxDistance, set3DListenerAttributes, set3DOcclusion -- were
// fmod_stub, so no positional sound ever attenuated with distance or panned:
// rushing water across the level played at the same level as water underfoot,
// and footsteps and dialogue sat under the ambience. log155 marks 418 of 617
// logged sounds FMOD_3D, so this is most of the mix, not an edge case.
//
// Implements FMOD Ex's default inverse rolloff (gain = mindistance/distance,
// flat inside mindistance, floored -- not silenced -- past maxdistance) plus a
// pan projected onto the listener's right vector. 2D sounds are untouched by
// design: music, UI and the ambient bed carry no position and play flat.
// Set to 0 to go back to every source at full volume, dead centre.
#define AUDIO_3D_ATTENUATION 1

// What the game's occlusion does to a sound. The game works it out itself
// (GetObstructionFactor: +0.4 for each wall and +0.55 for each placeable on
// the line from the sound to the listener, capped at 1.0) and the Android
// port hands it to FMOD, which was initialised with flags=0 and so turns it
// into plain volume: 1.0 is silence. A chest's sound starts inside the chest,
// the line hits the chest's own model and comes out at 1.0, so opening or
// closing a footlocker 2.6 m away was mixed at gain 0.000 (log v053-test).
// PC KOTOR ran this through EAX, which muffles rather than mutes.
//
// So: full occlusion takes AUDIO_OCCLUSION_MAX_ATTEN off the volume (0.6 is
// about -8 dB) and runs the sound through a one-pole low-pass that closes
// as occlusion rises. Set AUDIO_OCCLUSION_MUFFLE to 0 for the Android
// behaviour (linear volume, 1.0 = silent).
// Full-volume radius, in metres, for 3D sounds the game gives no min/max
// distance -- every voice sound (death cries, barks, the player's grunts). FMOD's
// default is 1.0, and the listener is the camera ~2 m behind the player, so
// those played at a third to a half even in melee (Dec 19). Sounds the game sets
// a range for are unaffected.
#define AUDIO_3D_DEFAULT_MINDIST 4.0f

// How far 3D sounds pan: 1.0 = a sound at the side plays from one speaker
// only, 0.5 = the far speaker keeps half. Vita speakers sit close together.
#define AUDIO_3D_PAN_WIDTH 0.5f

// The game's 3D voice cap (swkotor.ini "Number 3D Voices", engine range 16-63).
// The loader raises a lower value to this at boot; 16 ran out in fights and the
// game stopped sounds (a death cry) to make room. 0 = leave the ini alone.
#define AUDIO_MIN_3D_VOICES 32

#define AUDIO_OCCLUSION_MUFFLE    1
#define AUDIO_OCCLUSION_MAX_ATTEN 0.6f

// Probe: one [gui] log line per menu sound (gui_*) for each play, pause change,
// volume change, stop, steal, release and END, with how many 21 ms grains the
// mixer actually gave it and the loudest bus gain it reached. Capped at 1500
// lines. For the Dec 19 "menu sounds vanish when navigating fast" report;
// set back to 0 before a release.
#define AUDIO_GUI_TRACE 0
// With AUDIO_GUI_TRACE: also one [gui] line per in-memory sound effect when it
// ends or is stopped (name, volume, mixed level, output peak). Probe for the
// Dec 19 "enemy death sounds are quiet" report; 0 before a release.
#define AUDIO_ALL_SFX_TRACE 0

// Resuming a voice whose sound already ended fails, as it does in real FMOD,
// so the port's ResumeChannel / HandleChannelEnd fall back to RebootChannel
// (a fresh play). Answering OK left the game convinced the sound was still
// playing, forever: after one fast-navigation race every menu went silent
// (Dec 19). 0 = old behaviour.
#define AUDIO_DEAD_RESUME_REPLAY 1

// How the mix handles going over full scale. 1: soft-clip peaks above 80%
// and only turn the whole mix down for peaks beyond 2x, recovering in ~0.2 s.
// 0: the old limiter, which turned everything down for any over and took ~2 s
// to come back (heard as sound going quiet in and after combat at SFX 100).
#define AUDIO_SOFT_LIMIT 1

// Peak amplitude (in 16-bit steps) of a faint hiss mixed into every output
// sample so the Vita never receives pure digital silence. 8 is about -72 dBFS.
// Test for menu clicks coming out quiet after silence (Dec 19). 0 = off.
#define AUDIO_KEEPALIVE_NOISE 8

// Handedness of the 3D listener basis. FMOD Ex is left-handed by default and
// only switches when the game passes FMOD_INIT_3D_RIGHTHANDED to System::init.
// The two conventions produce exactly opposite right vectors, i.e. a mirrored
// stereo image -- inaudible as a defect, wrong every time. Left-handed takes
// up x forward, right-handed forward x up. The first listener update prints the
// resulting basis so it can be checked against known geometry on hardware.
// VERIFIED, do not flip on a hunch: FModAudioSystem::InitSystem passes flags=0
// to FMOD::System::init (an immediate `movs r2, #0` before the call), so
// FMOD_INIT_3D_RIGHTHANDED is not set and the game is left-handed. If the
// stereo image ever sounds mirrored, the cause is elsewhere.
#define AUDIO_3D_RIGHTHANDED 0

// Stream long audio assets instead of replacing them with timed silence.
//
// Music and long ambience decode to 14-24 MB of PCM, against a heap shared with
// the game -- a 15 MB decode is what crashed a session mid-area once already.
// Above STREAM_PCM_MAX an asset is now streamed: its compressed bytes stay
// resident and a small ring of decoded PCM is refilled as it plays, so a track
// costs about 1.5 MB and starts with no decode stall.
//
// Set to 0 to restore the previous behaviour exactly, where every such asset
// became a correctly-timed silent placeholder and the score was never audible.
#define AUDIO_STREAM_LONG_ASSETS 1

// Stream EVERY stream-mode asset (voice lines, ambient beds), not only those over
// STREAM_PCM_MAX. log201: each voice line was decoded whole on the game thread
// before it could start, freezing the frame for 200-350 ms per line. Anything the
// streamer cannot take (decoder cap reached, RIFF PCM) still decodes whole.
// Needs AUDIO_STREAM_LONG_ASSETS. 0 = stream only the oversized ones, as before.
#define AUDIO_STREAM_ALL 1

// Read a long stream's file in behind the decoder instead of all at once.
// log203: music and long ambient beds read 1.2-2.3 MB on the game thread before
// they could start, 160-520 ms of frozen frame at every track change. Now only
// the first 128 KB is read up front and a loader thread fetches the rest. Files
// up to 256 KB still load whole. 0 = read every stream whole, as before.
#define AUDIO_STREAM_PROGRESSIVE 1

// Decompressed-resource cache (lzma_cache.c), in KB; 0 disables it. log202: a
// sound the game replays several times a second (pl_doorstuck) cost ~36 ms per
// play, 29 of them LZMA re-decompressing the same 47 KB -- the engine's own
// resource cache lets go of it in between. One ring allocated at boot, so it
// cannot fragment the heap; outputs over 2 MB (area-load textures) are not kept.
#define LZMA_CACHE_KB (8 * 1024)
// Sounds get their own ring so an area load's burst of textures cannot flush
// them (it did: the same ambient was decompressed twice two minutes apart),
// and SND_PREFETCH fills it on an idle core while the area loads.
#define LZMA_SOUND_CACHE_KB (12 * 1024)
#define SND_PREFETCH 1

// Skip CExoIniInternal::WriteIniEntry calls that repeat a write already made
// this session (ini_write.c). log245: entering the equip tab rewrote the whole
// swkotor.ini 54 times with the same values, ~1.1 s.
#define INI_SKIP_UNCHANGED_WRITES 1

// Archive read cache (obb_cache.c), in KB; 0 disables it. log_4: each hover on
// the equipment screen re-read the same ~1.3 MB of textures from the card for
// the character preview, ~140 ms a time. One ring allocated at boot, like the
// LZMA cache. swkotor.ini [Vita Options] ObbCacheKB overrides it.
#define OBB_READ_CACHE_KB (8 * 1024)

// Frame lock, in fps: vitaGL flips at most every 60/FRAME_LOCK_FPS vblanks.
// log232: frames run 25-38 ms, so unlocked each one stays up for 2 or 3
// vblanks in turn and motion judders even at 30+ fps. A 30 lock shows every
// frame that fits in 33 ms for exactly 33 ms, and one that does not for 50.
// 0 or 60 = unlocked (vblank every frame) and the game's own 40 fps limiter
// lifted to 60 (main.c apply_frame_lock); 30; 20.
// swkotor.ini [Vita Options] FrameLock overrides it.
#define FRAME_LOCK_FPS 30

// Shadow distance, in metres: creatures farther than this from the camera
// cast no shadow. The engine's own value (libKOTOR maxshadowdist) is 35.
// log-2026-10-31-32bit: with Shadows on, Upper City South spends 10-13 ms a
// frame building shadow volumes on the CPU for every creature in range.
// log-2026-10-31-shadow20: 20 m saved ~1 ms there (8.2 -> 7.4), inside the
// area's own variance, so the default stays the original 35.
// swkotor.ini [Vita Options] ShadowDistance overrides it.
#define SHADOW_DISTANCE_M 35

// Server/render overlap (srv_overlap.h): the server's AI tick runs on core 1
// during the 3D pass instead of after it. SRV_OVERLAP_BUILD 0 compiles it out;
// SRV_OVERLAP is the default, swkotor.ini [Vita Options] ServerOverlap
// overrides it (0 = the old order). The worker's stack holds the AI's script
// VM and pathfinding; the game thread gets 4 MB.
#define SRV_OVERLAP_BUILD 1
#define SRV_OVERLAP 1
#define SRV_OVERLAP_STACK (2 * 1024 * 1024)

// Draw distance cap, in metres; 0 = the area's own fog end. The engine culls
// at the fog end, which is 500 m in Dantooine's open areas. Only areas that
// have fog on are capped. log250: a 150 m cap left Dantooine's render cost
// unchanged (18.2 vs 18.4 ms) and only added haze, so it is off by default.
// swkotor.ini [Vita Options] DrawDistance overrides it.
#define DRAW_DISTANCE_M 0

// Grass wind. With Grass on, CAurTriangleBin::UpdateGrassForWind re-bends every
// blade on the CPU each frame; log250: Grass+Shadows+Frame Buffer took Dantooine
// from 26-29 fps to 18-20. 0 clears the engine's enablegrasswind so the grass
// stands still. swkotor.ini [Vita Options] GrassWind overrides it.
#define GRASS_WIND 0

// Upload textures as 16-bit instead of 32-bit.
//
// The live-texture census (log161) is emphatic that nothing leaks: 1,014,190 KB
// uploaded against 920,002 KB released over 28 minutes, balancing to the byte.
// The problem is that the working set does not FIT -- it peaks at 102,639 KB
// against the Vita's fixed 96 MB of CDRAM -- so vitaGL evicts and re-uploads
// continuously, runs at a few hundred KB free, and the picture starts tearing.
// VRAM cannot be raised to meet it; MEMORY_VITAGL_THRESHOLD_MB governs system
// RAM, not CDRAM. The only lever is making the textures smaller.
//
// RGBA8 -> RGBA4444 and RGB8 -> RGB565 halves the footprint to roughly 51 MB,
// which fits with room to spare. Ordered 4x4 Bayer dithering keeps the banding
// down; without it, gradients and skies posterise badly at 4 bits a channel.
//
// Render targets and cube maps are left alone: an FBO's attachment format is
// not ours to change, and the environment map is 64x64x6 and not worth the
// risk. Textures we convert are remembered per id so glTexSubImage2D can
// match, since a byte-typed sub-upload into a 4444 texture would corrupt it.
// Set to 0 to go back to full-precision uploads. swkotor.ini [Vita Options]
// TextureBits=32 overrides it (anything else means 16).
#define GL_TEX16_CONVERT 1

#endif
