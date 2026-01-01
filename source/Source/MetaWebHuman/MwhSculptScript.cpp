// The mwh.* console commands and the scripts they make: every scripted verb queues itself as a script line, and the local controller runs
// the lines one at a time through the same code as the mouse and the panel (the web harness's exec= steps, -ExecCmds, a page's ?mwhrun=,
// mwh.scriptfile). The rest of the controller is MwhSculptPlayerController.cpp.
#include "MwhSculptPlayerController.h"
#include "MwhSculptInternal.h"

#include "Algo/Count.h"
#include "DNAReader.h"
#include "Camera/CameraActor.h"
#include "Camera/CameraComponent.h"
#include "Components/LightComponent.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Engine/Texture2D.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GenericPlatform/GenericPlatformMisc.h"
#include "GroomAsset.h"
#include "GroomComponent.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformTime.h"
#include "ImageCore.h"
#include "ImageUtils.h"
#include "JsonObjectConverter.h"
#include "Misc/App.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "MwhAnimTypes.h"
#include "MwhBodyAppearance.h"
#include "MwhBodyTypes.h"
#include "MwhFaceAppearance.h"
#include "MwhGroomBinding.h"
#include "MwhLiveFace.h"
#include "MwhPage.h"
#include "MwhPatchCount.h"
#include "MwhPerf.h"
#include "MwhRigTools.h"
#include "MwhSceneDump.h"
#include "MwhSkinMaps.h"
#include "MwhStage.h"
#include "MwhTextureStreaming.h"
#include "MwhViewportBar.h"
#include "MwhWebcam.h"
#include "UObject/UObjectIterator.h"
#include "UnrealClient.h"

TArray<FString>& MwhSculpt::QueuedScriptLines()
{
	static TArray<FString> Lines;
	return Lines;
}

namespace
{
	// Every scripted verb is a console command that queues itself (so -ExecCmds and the web harness's exec= steps work
	// before the face is ready, and run strictly one after another)
	struct FMwhScriptCommands
	{
		TArray<TUniquePtr<FAutoConsoleCommand>> Commands;
		FMwhScriptCommands()
		{
			const TCHAR* Verbs[][2] = {
				{ TEXT("drag"), TEXT("mwh.drag <handle> <dx> <dy> [seconds] [holdshot]: drag a handle (Sculpt) by dx,dy pixels of a 1080-line screen") },
				{ TEXT("blend"), TEXT("mwh.blend <handle|-1> <dx> <dy> [seconds] [holdshot]: drag a handle in the blend circle (-1: every region)") },
				{ TEXT("stroke"), TEXT("mwh.stroke <handle> <dx> <dy> [seconds] [holdshot]: mwh.drag as the pointer does it: it takes its Undo step with the first change") },
				{ TEXT("blendstroke"), TEXT("mwh.blendstroke <handle|-1> <dx> <dy> [seconds] [holdshot]: mwh.blend, with the pointer's Undo step") },
				{ TEXT("blendboth"), TEXT("mwh.blendboth <handle|-1> <dx> <dy> [seconds] [holdshot]: mwh.blendstroke with Shift+Ctrl held: the head and the body, every region") },
				{ TEXT("after"), TEXT("mwh.after <seconds> <step>: run a step that many seconds from now, whatever the steps behind this line wait for (tests of two actions inside one)") },
				{ TEXT("blendto"), TEXT("mwh.blendto <preset> [both|head|body] [preset]: a double click on the preset's tile in the Blend library, or its menu's two entries; a second preset is double-clicked right behind it") },
				{ TEXT("blendslots"), TEXT("mwh.blendslots <preset|-> <preset|-> <preset|->: the blend tool's three presets") },
				{ TEXT("blendoption"), TEXT("mwh.blendoption proportions|features|both") },
				{ TEXT("preset"), TEXT("mwh.preset <name>: load a Creator preset (face and look)") },
				{ TEXT("import"), TEXT("mwh.import <path> [<path> ...]: import a .mwh file, a MetaHuman's .dna with its MigrationInfo.json, a DCC export (.zip), .dna files or a folder of them (native runs)") },
				{ TEXT("export"), TEXT("mwh.export character|dcc|dna|geometry|textures [<directory> [head] [body] [fullbody] [folder] [archive=<name>]]: the Export tab's tools; without a directory a web page downloads the files; head, body and fullbody pick those parts alone, folder writes the DCC files without a ZIP") },
				{ TEXT("share"), TEXT("mwh.share [open [new]]: Export > Character File's Make Link (the link of the character as it is now, in a UE_RUN MWH_SHARE line); open: the last link made is opened, as one pasted into the page's address bar (new: as by a visitor who has not had its preset on)") },
				{ TEXT("save"), TEXT("mwh.save: the Save button (Ctrl+S): the character's .mwh file, under Saved/MwhIO/export in a native run") },
				{ TEXT("name"), TEXT("mwh.name [<name>]: give the character a name (underscores for spaces); a UE_RUN MWH_NAME line says its name and whether it is unsaved") },
				{ TEXT("dnaapply"), TEXT("mwh.dnaapply [<scale> <rotation> <translation> [<joints> [<isolate>]]]: the Import panel's Apply on the last DNA import's files, with its Align boxes (1 1 1), Estimate Joints from Mesh (0) and Isolate Head from Body (0)") },
				{ TEXT("mine"), TEXT("mwh.mine [list | new <name> | open, apply, blend, duplicate, delete, file <name> | slot <name> <0..2> | rename <name> <to> | preset <name> <0|1>]: the saved characters, by their names (underscores for spaces); a UE_RUN MWH_MINE line for each") },
				{ TEXT("newcharacter"), TEXT("mwh.newcharacter: the New button: the blank character, a history step") },
				{ TEXT("picture"), TEXT("mwh.picture: the Picture button (F9): a PNG of the picture beside the panel, under Saved/MwhIO/export in a native run") },
				{ TEXT("compare"), TEXT("mwh.compare [stop]: the Compare button: keeps the character as A, then switches between A and the one on screen last (UE_RUN MWH_COMPARE); stop lets both go") },
				{ TEXT("viewdump"), TEXT("mwh.viewdump: what the character's file keeps of the view (UE_RUN MWH_VIEW)") },
				{ TEXT("dnareplace"), TEXT("mwh.dnareplace [<mesh> <joints> [<auto-rig helpers> <import helpers>]]: From DNA's Replace on the last DNA import's files, without their rigs (1 1 1 1)") },
				{ TEXT("dnawholerig"), TEXT("mwh.dnawholerig: From DNA's Replace with Import Whole Rig on the last DNA import's files") },
				{ TEXT("templateapply"), TEXT("mwh.templateapply [<replace> <by uvs> <scale> <rotation> <translation> <A pose> <estimate joints> <isolate>]: From Template's Apply on the mesh files it has (0 1 1 1 1 1 0 0); mwh.import <file.glb> gives them and applies them once") },
				{ TEXT("dnainfo"), TEXT("mwh.dnainfo <file.dna>: how the file is labelled and where its first mesh lies, read raw and as the import reads it (UE_RUN MWH_DNAINFO)") },
				{ TEXT("waitimport"), TEXT("mwh.waitimport [seconds]: wait for an import made by the page's test harness (a drop) to finish") },
				{ TEXT("docdump"), TEXT("mwh.docdump <name>: the character as a file holds it (look, wardrobe, face and body states) to Saved/MwhIO/<name>_*") },
				{ TEXT("ownmap"), TEXT("mwh.ownmap on|off: Enable Texture Overrides; mwh.ownmap <map> <path>|none: a picture file for a map of the skin (FaceBasecolor, FaceNormal, BodyBasecolor ...: MwhSkinMaps.cpp), or none (native runs)") },
				{ TEXT("set"), TEXT("mwh.set <look path> <value>: e.g. SkinSettings.Skin.U 0.3, MakeupSettings.Eyes.Type CatEye") },
				{ TEXT("look"), TEXT("mwh.look <file>: load a whole look (JSON, as mwh.lookdump writes it)") },
				{ TEXT("lookdump"), TEXT("mwh.lookdump <name>: write the look and every material parameter to Saved/MwhP3/<name>_*.json") },
				{ TEXT("panel"), TEXT("mwh.panel presets|blend|sculpt|teeth|skin|eyes|makeup|teethmaterials") },
				{ TEXT("skinperf"), TEXT("mwh.skinperf <tag>: log the last tone update and texture set fetch times") },
				{ TEXT("skindetail"), TEXT("mwh.skindetail [auto|2k|4k]: the skin textures' choice, and what the skin shows (UE_RUN MWH_SKINDETAIL)") },
				{ TEXT("fps"), TEXT("mwh.fps <seconds> [tag]: log the frame rate over the window") },
				{ TEXT("tonesweep"), TEXT("mwh.tonesweep <seconds> [tag]: move the skin tone every frame for the window; log frame rate and tone update times") },
				{ TEXT("reference"), TEXT("mwh.reference <albedo png|off>: native checks only, a precomputed albedo instead of the synthesis") },
				{ TEXT("randomize"), TEXT("mwh.randomize [magnitude]: a random face") },
				{ TEXT("reset"), TEXT("mwh.reset: back to the archetype face") },
				{ TEXT("checksum"), TEXT("mwh.checksum <tag>: log the committed vertices' checksum") },
				{ TEXT("dump"), TEXT("mwh.dump <name>: write the committed vertices to Saved/MwhP2/<name>.bin") },
				{ TEXT("stats"), TEXT("mwh.stats <tag>: log drag timings and memory") },
				{ TEXT("shot"), TEXT("mwh.shot <name>: a screenshot (native: Saved/MwhP2/shots; web: asks the page harness)") },
				{ TEXT("wait"), TEXT("mwh.wait <seconds>") },
				{ TEXT("orbit"), TEXT("mwh.orbit <yaw> <pitch> <distance> [x y z]: place the camera at the editing lens (the distance as for a 30-degree lens: the same picture), round its target or the given point") },
				{ TEXT("hud"), TEXT("mwh.hud <0|1>: hide or show the overlay and the panel") },
				{ TEXT("symmetry"), TEXT("mwh.symmetry <0|1>") },
				{ TEXT("handles"), TEXT("mwh.handles: log the handles' positions") },
				{ TEXT("done"), TEXT("mwh.done: log UE_RUN MWH_TEST_DONE") },
				{ TEXT("pacing"), TEXT("mwh.pacing [tag]: log the browser's input latency limiter since the last call (UE_RUN MWH_PACING: its waits, the presents counted)") },
				{ TEXT("retry"), TEXT("mwh.retry: log the failure shown (UE_RUN MWH_FAILURE_SHOWN) and press its Retry, if there is one") },
				{ TEXT("undo"), TEXT("mwh.undo: the history's Undo button (Ctrl+Z)") },
				{ TEXT("redo"), TEXT("mwh.redo: the history's Redo button (Ctrl+Y)") },
	{ TEXT("historygo"), TEXT("mwh.historygo <n>: the history list's row n: the character after its first n steps (0: before all); logs the list") },
				{ TEXT("quit"), TEXT("mwh.quit: exit (native)") },
				// the body
				{ TEXT("body"), TEXT("mwh.body: load the body (as the Body panel's first use does) and wait for it") },
				{ TEXT("bodyset"), TEXT("mwh.bodyset <measurement> <value> [seconds]: drag a measurement slider (pins it) to the value") },
				{ TEXT("bodypin"), TEXT("mwh.bodypin <measurement> <0|1>: pin or release a measurement") },
				{ TEXT("bodytype"), TEXT("mwh.bodytype <f_med_nrw..m_tal_ovw|blendable|fit>: a fixed body type, the blendable body, or the parametric fit") },
				{ TEXT("bodyreset"), TEXT("mwh.bodyreset: back to the archetype body") },
				{ TEXT("bodydelta"), TEXT("mwh.bodydelta <0..1> [steps]: the body's global delta, set at once or as the slider's drag in this many steps") },
				{ TEXT("bodypreset"), TEXT("mwh.bodypreset <name>: a preset's body only") },
				{ TEXT("bodyblendslots"), TEXT("mwh.bodyblendslots <preset|-> <preset|-> <preset|->: the body blend's three presets") },
				{ TEXT("bodyblendoption"), TEXT("mwh.bodyblendoption skeleton|shape|both") },
				{ TEXT("bodyblend"), TEXT("mwh.bodyblend <region|-1> <dx> <dy> [seconds] [holdshot]: drag a body region handle in the blend circle") },
				{ TEXT("bodyranges"), TEXT("mwh.bodyranges <scale by height 0|1> <unlocked 0|1>: the measurement sliders' ranges") },
				{ TEXT("anim"), TEXT("mwh.anim <name|none> [hold seconds]: play a body animation (the face follows), held at a time if given") },
				{ TEXT("frame"), TEXT("mwh.frame face|body|neck [yaw] [distance]|bone <name> [yaw] [distance]: frame the face, the whole body, the neck seam or a bone as posed now") },
				{ TEXT("measurements"), TEXT("mwh.measurements <tag>: log every body measurement (pin, target, measured, range)") },
				{ TEXT("bodydump"), TEXT("mwh.bodydump <name>: write the committed body vertices to Saved/MwhP2/<name>.bin") },
				{ TEXT("earlydump"), TEXT("mwh.earlydump [file]: write the preset on screen (as it comes, nothing edited, at rest) as the start shows it before the models are loaded (both meshes' LOD0, the body's reference pose), by default to the content folder's MwhRig/early_<preset>.bin (mwh.Start.Early); again after every change of the preset, the meshes or the models") },
				{ TEXT("facebodydump"), TEXT("mwh.facebodydump [file]: write what the face reads of the body it sits on now (joints, head vertices, seam normals) to the file, by default the content folder's MwhRig/face_default_body.bin, which the face model starts on (mwh.Face.DefaultBody); run it on the default body (mwh.body first)") },
				{ TEXT("meshdump"), TEXT("mwh.meshdump <name>: write the body and face LOD0 positions, UV 0 and triangles to Saved/MwhP2/<name>_body_* and <name>_face_*") },
				{ TEXT("bodylook"), TEXT("mwh.bodylook <name>: write the body material's parameters to Saved/MwhP3/<name>_body_params.json") },
				{ TEXT("seam"), TEXT("mwh.seam <tag>: log the neck seam gap (the face's head vertices against the body's)") },
				{ TEXT("bones"), TEXT("mwh.bones <tag>: log face and body as posed now (bounds, drawn LOD, a few bones)") },
				{ TEXT("skinweights"), TEXT("mwh.skinweights <tag>: log how far the body model's LOD0 skin weights are from the cooked mesh's") },
				// the rig and the preview
				{ TEXT("rig"), TEXT("mwh.rig [dump tag|-] [reference DNA [morph]]: rig the face (and the body's correctives) now and wait; a tag writes the model's inputs and predicted values to Saved/MwhP6; a reference DNA (a cloud rig; legacy:<file> for a Bridge download's) replaces the prediction, its blend shapes shown at held frames, or with morph as the face's GPU morph targets driven by RigLogic") },
				{ TEXT("preview"), TEXT("mwh.preview: open the animation preview (rigs if needed, plays the default clip) and wait") },
				{ TEXT("clip"), TEXT("mwh.clip <name|none> [hold seconds|peak]: play a preview clip (Idle, AngerA, HappyPose, BodyROM, ...), held at a time if given (peak: the face clip's strongest frame)") },
				{ TEXT("animmaps"), TEXT("mwh.animmaps [tag]: logs the face's animated maps (wrinkle maps) shown and their weights on the skin (UE_RUN MWH_ANIMATED_WEIGHTS)") },
				{ TEXT("pause"), TEXT("mwh.pause <0|1>: pause or play the preview") },
				{ TEXT("env"), TEXT("mwh.env <Studio|Split|Fireside|Moonlight|Tungsten|Portrait|RedLantern|TextureBooth>: the lighting environment, and wait for it") },
				{ TEXT("turntable"), TEXT("mwh.turntable <degrees per second>: turn the MetaHuman (0 stops, facing the front)") },
				{ TEXT("framing"), TEXT("mwh.framing face|upper|body|far|hands|feet: the Creator's camera framings, from the front (the feet from above)") },
				{ TEXT("quality"), TEXT("mwh.quality epic|high|medium: the Rendering Quality menu's choice (UE_RUN MWH_QUALITY_PROFILE)") },
				{ TEXT("viewmode"), TEXT("mwh.viewmode lit|unlit|detail|lighting: the View Modes menu's choice (UE_RUN MWH_VIEW_MODE)") },
				{ TEXT("correctives"), TEXT("mwh.correctives <0|1>: the body's correctives (RigLogic on the body DNA) off or on (CVar mwh.Body.Correctives)") },
				{ TEXT("rigstats"), TEXT("mwh.rigstats <tag>: log rig timings and the preview's frame rate") },
				{ TEXT("clipscan"), TEXT("mwh.clipscan <clip> <word...|*>: log when the clip's controls whose names have a word peak (checks of the rig)") },
				{ TEXT("rigpack"), TEXT("mwh.rigpack <name> <rig DNA|legacy:Bridge DNA> [out file]: write the face's baked rig (its DNA without blend shape deltas, its blend shapes as morph buffers) to Content/MwhRig/Packs") },
				{ TEXT("facedump"), TEXT("mwh.facedump <tag> [info]: write LOD 0's vertices as drawn now to Saved/MwhRig (checks of the rig; info: also the rest pose and each vertex's bone)") },
				{ TEXT("dnastats"), TEXT("mwh.dnastats <DNA file>: log what the DNA holds (layers, blend shapes per LOD 0 mesh, checksums)") },
				{ TEXT("click"), TEXT("mwh.click preset|outfit|presetoutfit|<groom slot>|body|faceclip|bodyclip|play <name|none>: what a click on that tile does, without waiting for it (tests of quick switches)") },
				{ TEXT("settle"), TEXT("mwh.settle: wait until nothing is fetched, fitted or loading any more, then log what is on screen (UE_RUN MWH_SETTLED)") },
				{ TEXT("groom"), TEXT("mwh.groom <Hair|Eyebrows|Eyelashes|Beard|Mustache|Peachfuzz> <item|none>: wear a groom, and wait until it is on the face") },
				{ TEXT("outfit"), TEXT("mwh.outfit <item|-item|none> [size|auto]: wear an outfit item by the wardrobe's rules (a top keeps the bottom; -item takes one off; none: every garment and the Sports Set), and wait until it is fitted to the body") },
				{ TEXT("outfitsize"), TEXT("mwh.outfitsize <size|auto> [item]: a garment's size (auto: the Creator's pick for the body; no item: the top's layer)") },
				{ TEXT("presetoutfit"), TEXT("mwh.presetoutfit <name>: a legacy preset's outfit (the Wardrobe's Legacy preset outfits tile: by its name or a preset's that wore it), its garments with its colours; again: off") },
				{ TEXT("cards"), TEXT("mwh.cards <0|1>: the Creator's Always Use Hair Cards") },
				{ TEXT("hide"), TEXT("mwh.hide <grooms|outfit> <0|1>: the Creator's Grooms / Outfit Clothing Hidden preview switches") },
				{ TEXT("previewmaterial"), TEXT("mwh.previewmaterial <topology|skin|clay>: the toolbar's Preview Material (a new character opens in Topology, as the Creator's)") },
				{ TEXT("search"), TEXT("mwh.search <text|->: the Wardrobe's search text (-: none)") },
				{ TEXT("wardrobetab"), TEXT("mwh.wardrobetab <outfits|Hair|Eyebrows|...>: the Wardrobe's section, as its tab") },
				{ TEXT("pick"), TEXT("mwh.pick <slot|outfit> <item|none>: pick (or unpick) a Wardrobe tile, as a Ctrl-click does") },
				{ TEXT("wearpicked"), TEXT("mwh.wearpicked: wear the picked tiles (per slot the last picked)") },
				{ TEXT("takeoffpicked"), TEXT("mwh.takeoffpicked: take the picked tiles off where they are worn") },
				{ TEXT("preparepicked"), TEXT("mwh.preparepicked [0]: the Prepare button on the picked tiles (0: Unprepare); it does not wait (UE_RUN MWH_PREPARED)") },
				{ TEXT("panelscroll"), TEXT("mwh.panelscroll <px>: scroll the panel's content (a control below the fold in a shot)") },
				{ TEXT("uiwhere"), TEXT("mwh.uiwhere: log where the Wardrobe's tiles, section headers and Accessory buttons are on the canvas (UE_RUN MWH_UI_AT; tests that click)") },
				{ TEXT("wear"), TEXT("mwh.wear <slot|outfit> <parameter> <value|(R=.. G=.. B=.. A=..)>: a worn item's instance value") },
				{ TEXT("wardrobe"), TEXT("mwh.wardrobe <tag>: log what is worn, its timings and the memory") },
				{ TEXT("outfitdump"), TEXT("mwh.outfitdump <name> [layer 0 top|1 bottom|2 shoes|3 outer|all: each as <name>_L<layer>] [posed]: write the fitted outfit's LOD0 (positions, skin weights, CPU-skinned in the pose shown) and the body's to Saved/MwhDumps/<name>*.bin; with 'posed' only <name>_posed.bin (one more pose of a garment dumped whole before)") },
				{ TEXT("outfitposes"), TEXT("mwh.outfitposes add <name> | save: the bake of the poses the legacy garments' weights are fitted to: add the body's pose shown now, then write Content/MwhRig/OutfitPoses.bin") },
				{ TEXT("legacyref"), TEXT("mwh.legacyref <skeletal mesh object path|off>: checks: a legacy garment's own mesh as Epic made it, with its own materials, on the body (posed by it), in the colours and in place of the worn garment made from it") },
				{ TEXT("outfitcheck"), TEXT("mwh.outfitcheck <tag> [layer]: log how the outfit sits on the body in the pose shown (vertices inside the body, stretched edges)") },
				{ TEXT("picks"), TEXT("mwh.picks <slot|outfit|preset> <seconds apart> <item> <item> ...: tiles clicked one after another without waiting, then wait for the last") },
				{ TEXT("camera"), TEXT("mwh.camera <x> <y> <z> <pitch> <yaw> <roll> <hfov>: a world camera, as a Creator capture recorded it") },
				{ TEXT("lightrotation"), TEXT("mwh.lightrotation <degrees>: the character's light rotation (the Creator's viewport setting)") },
				{ TEXT("exec"), TEXT("mwh.exec <console command>: run a console command at this point of the script (a cvar, scalability)") },
				{ TEXT("scenedump"), TEXT("mwh.scenedump <name>: write the lights, the visible materials, the view's final post-process settings and every cvar to Saved/MwhDumps/<name>_scene.json (look-parity checks)") },
				{ TEXT("lights"), TEXT("mwh.lights transmission <0|1> | shadows <0|1> | solo <light actor name|all>: every light of the stage at once (look-parity checks)") },
				{ TEXT("streamall"), TEXT("mwh.streamall [seconds]: every texture of every visible mesh at full resolution for that long (look-parity checks; natively and in the browser alike)") },
				// H1: the hair simulation
				{ TEXT("hairsim"), TEXT("mwh.hairsim [tag]: log each worn groom's simulation (natively in an editor build Epic's solver is compiled first), and wait until every simulated groom's solver runs") },
				// secondary motion (Docs/SM_INTEGRATION.md)
				{ TEXT("reach"), TEXT("mwh.reach <l|r> <region> [press cm] [in s] [hold s] [out s]: a test of the limb fix: a palm brought onto a soft region (belly, breast_l, ...) where its tissue is deepest, pressed in, held, taken away") },
				{ TEXT("animrate"), TEXT("mwh.animrate <rate>: the preview clip's play rate (as the Play Rate box: 0.05 to 10; negative plays backwards)") },
				{ TEXT("hop"), TEXT("mwh.hop [height cm] [air s] [pelvis|root] [crouch cm]: a test of vertical body motion: a crouch, a push-off, a ballistic flight and a landing of the pelvis (or the root), under whatever clip plays") },
				{ TEXT("headturn"), TEXT("mwh.headturn [yaw] [nod] [tilt] [seconds] [hold s] [back 0|1]: a test of the hair's motion: the head alone turned by these angles (degrees; the nod takes the chin down), 0.3 of it at each neck joint and 0.4 at the head, eased over the seconds, held and, with back 1, turned back; prints UE_RUN MWH_HEADTURN with the times. Without back it stays until the next mwh.headturn (0 0 0 brings it back)") },
				{ TEXT("waitframes"), TEXT("mwh.waitframes <n>: goes on that many frames later: on a fixed time step that is n / fps seconds of the game's time, whatever the machine's speed (mwh.wait counts real seconds)") },
				{ TEXT("hairrestart"), TEXT("mwh.hairrestart: a test: every simulated groom starts again from its groomed shape (as after a change of groom); prints UE_RUN MWH_HAIR_RESTART") },
				{ TEXT("sec"), TEXT("mwh.sec [tag]: log the secondary motion's state: the soft regions on the body at hand, the colliders given to the hair and the cloth, the limb fix's last frame") },
				// the webcam (Docs/WEBCAM_ROUND.md)
				{ TEXT("webcam"), TEXT("mwh.webcam on|off|neutral|mirror <0|1>|preview <0|1>|brow <1 to 2>|freeze <name>|unfreeze|status: the Rig & Animate panel's Webcam (the browser only); every call prints UE_RUN MWH_WEBCAM with the state, the frames solved and the timing; freeze holds the face at the camera's latest frame and asks for the page's picture (HARNESS SHOT <name>)") },
				{ TEXT("clipcsv"), TEXT("mwh.clipcsv <clip> <file>: the face clip's control curves, one row per frame, to Saved/MwhP2/<file> (what a test of the webcam compares with)") },
				{ TEXT("record"), TEXT("mwh.record <name> <seconds> [every] [clip] [start s]: natively a frame every [every] game frames as the game runs (a fixed time step: -UseFixedTimeStep -FPS=60), to Saved/MwhP2/shots/<name>_0000.png...; a preview clip played before restarts on the first frame; in the browser the same frames read back within their frame (on the game's own step: the web target has no fixed step), as JPEGs in Saved/MwhP2/rec (the page's OPFS)") },
			};
			for (const auto& Verb : Verbs)
			{
				const FString Name = Verb[0];
				Commands.Add(MakeUnique<FAutoConsoleCommand>(*(TEXT("mwh.") + Name), Verb[1],
					FConsoleCommandWithArgsDelegate::CreateLambda([Name](const TArray<FString>& Args)
						{
							AMwhSculptPlayerController::QueueScriptLine(Name + TEXT(" ") + FString::Join(Args, TEXT(" ")));
						})));
			}
		}
	};
	FMwhScriptCommands GScriptCommands;

	// a long script from a file (a command line holds 32 KB): mwh.scriptfile <file>, steps separated by lines or commas, with or without the "mwh." prefix
	FAutoConsoleCommand GScriptFileCommand(TEXT("mwh.scriptfile"), TEXT("mwh.scriptfile <file>: queue the script steps in a text file (one per line or separated by commas)"),
		FConsoleCommandWithArgsDelegate::CreateLambda([](const TArray<FString>& Args)
			{
				FString Text;
				if (Args.IsEmpty() || !FFileHelper::LoadFileToString(Text, *FString::Join(Args, TEXT(" "))))
				{
					UE_LOGF(LogMwhSculpt, Warning, "MWH scriptfile: cannot read %ls", Args.IsEmpty() ? TEXT("(no file)") : *Args[0]);
					return;
				}
				TArray<FString> Steps;
				Text.ReplaceInline(TEXT("\r"), TEXT(""));
				Text.ReplaceInline(TEXT("\n"), TEXT(","));
				Text.ParseIntoArray(Steps, TEXT(","), true);
				int32 Count = 0;
				for (FString Step : Steps)
				{
					Step.TrimStartAndEndInline();
					if (Step.StartsWith(TEXT("mwh."), ESearchCase::IgnoreCase))
					{
						Step.RightChopInline(4);
					}
					if (!Step.IsEmpty())
					{
						AMwhSculptPlayerController::QueueScriptLine(Step);
						++Count;
					}
				}
				UE_LOGF(LogMwhSculpt, Display, "UE_RUN MWH_SCRIPTFILE steps=%d", Count);
			}));
}

void AMwhSculptPlayerController::QueueScriptLine(const FString& Line)
{
	MwhSculpt::QueuedScriptLines().Add(Line.TrimStartAndEnd());
}

void AMwhSculptPlayerController::BeginWebRecording()
{
	EndWebRecording();
	if (!GEngine || !GEngine->GameViewport)
	{
		return;
	}
	// the fixed time step for the recording where the target supports it (a frame read back would then cost wall time, never
	// game time). The web game target is built without WITH_FIXED_TIME_STEP_SUPPORT, so in the browser this does nothing and
	// the frames are on the game's own variable step.
	bRecordFixedStepWas = FApp::UseFixedTimeStep();
	RecordFixedDeltaWas = FApp::GetFixedDeltaTime();
	FApp::SetFixedDeltaTime(1.0 / 60.0);
	FApp::SetUseFixedTimeStep(true);
	RecordFramesWritten = 0;
	RecordShotPath.Reset();
	RecordShotHandle = GEngine->GameViewport->OnScreenshotCaptured().AddWeakLambda(this, [this](int32 Width, int32 Height, const TArray<FColor>& Pixels)
		{
			if (RecordShotPath.IsEmpty() || Pixels.Num() != Width * Height)
			{
				return;
			}
			if (MwhPatchCount::IsOn())
			{
				MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_PATCH frame=%s clip_s=%.3f %s"), *FPaths::GetBaseFilename(RecordShotPath), GetFace() ? GetFace()->GetAnimationTime() : 0.0,
					*MwhPatchCount::Count(Width, Height, Pixels).ToString()));
				++RecordFramesWritten;
				RecordShotPath.Reset();
				return;
			}
			// (JPEG at quality 95: the page harness copies every image of the OPFS out in one call; PNGs of a whole recording
			// would not fit through it)
			if (FImageUtils::SaveImageByExtension(*RecordShotPath, FImageView(Pixels.GetData(), Width, Height), 95))
			{
				++RecordFramesWritten;
			}
			RecordShotPath.Reset();
		});
}

void AMwhSculptPlayerController::EndWebRecording()
{
	if (RecordShotHandle.IsValid())
	{
		if (GEngine && GEngine->GameViewport)
		{
			GEngine->GameViewport->OnScreenshotCaptured().Remove(RecordShotHandle);
		}
		RecordShotHandle.Reset();
		FApp::SetUseFixedTimeStep(bRecordFixedStepWas);
		FApp::SetFixedDeltaTime(RecordFixedDeltaWas);
	}
	RecordShotPath.Reset();
}

// -------------------------------------------------------------------------------------------------------------------
// Script

void AMwhSculptPlayerController::TakeShot(const FString& Name)
{
	if (MwhSculpt::IsWebPlatform())
	{
		// the page harness (run_page.py) screenshots the page when a console line says so (in every configuration)
		MwhPage::Line(TEXT("HARNESS SHOT ") + Name);
	}
	else
	{
		const FString Path = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("MwhP2/shots") / (Name + TEXT(".png")));
		FScreenshotRequest::RequestScreenshot(Path, /*bInShowUI*/ true, /*bAddFilenameSuffix*/ false);
		UE_LOGF(LogMwhSculpt, Display, "MWH shot %ls", *Path);
	}
}

bool AMwhSculptPlayerController::SetLookField(const FString& Path, const FString& Value)
{
	FMwhFaceLook L = GetLook();
	const UStruct* Struct = FMwhFaceLook::StaticStruct();
	void* Container = &L;
	TArray<FString> Parts;
	Path.ParseIntoArray(Parts, TEXT("."));
	for (int32 Index = 0; Index < Parts.Num(); ++Index)
	{
		FProperty* Prop = Struct ? Struct->FindPropertyByName(FName(*Parts[Index])) : nullptr;
		if (!Prop)
		{
			UE_LOGF(LogMwhSculpt, Warning, "MWH set: no field %ls in %ls", *Parts[Index], *Path);
			return false;
		}
		void* ValuePtr = Prop->ContainerPtrToValuePtr<void>(Container);
		if (Index == Parts.Num() - 1)
		{
			// a struct value may come with spaces for commas (command lists split on commas): (R=0.3 G=0.1 B=0.1 A=1)
			FString Text = Value;
			if (Text.StartsWith(TEXT("(")))
			{
				Text.ReplaceInline(TEXT(" "), TEXT(","));
			}
			if (!Prop->ImportText_Direct(*Text, ValuePtr, nullptr, PPF_None))
			{
				UE_LOGF(LogMwhSculpt, Warning, "MWH set: %ls does not take %ls", *Path, *Value);
				return false;
			}
			break;
		}
		const FStructProperty* StructProp = CastField<FStructProperty>(Prop);
		if (!StructProp)
		{
			UE_LOGF(LogMwhSculpt, Warning, "MWH set: %ls is not a struct in %ls", *Parts[Index], *Path);
			return false;
		}
		Struct = StructProp->Struct;
		Container = ValuePtr;
	}
	ChangeLook(L);
	return true;
}

void AMwhSculptPlayerController::DumpLook(const FString& Name) const
{
	const AMwhLiveFace* Face = GetFace();
	if (!Face)
	{
		return;
	}
	const FString Dir = FPaths::ProjectSavedDir() / TEXT("MwhP3");
	FString Json;
	FJsonObjectConverter::UStructToJsonObjectString(Face->GetLook(), Json);
	const FString LookFile = Dir / (Name + TEXT("_look.json"));
	FFileHelper::SaveStringToFile(Json, *LookFile);
	const FString ParamsFile = Dir / (Name + TEXT("_params.json"));
	const bool bParams = Face->GetAppearance() && Face->GetAppearance()->DumpParameters(ParamsFile);
	UE_LOGF(LogMwhSculpt, Display, "UE_RUN MWH_LOOKDUMP name=%ls params=%d look=%ls", *Name, bParams ? 1 : 0, *FPaths::ConvertRelativePathToFull(LookFile));
}

bool AMwhSculptPlayerController::StartScriptStep(const FString& Line)
{
	TArray<FString> Words;
	Line.ParseIntoArrayWS(Words);
	if (Words.IsEmpty())
	{
		return false;
	}
	AMwhLiveFace* Face = GetFace();
	const FString Verb = Words[0].ToLower();
	auto Arg = [&Words](int32 Index, const TCHAR* Default) { return Words.IsValidIndex(Index) ? Words[Index] : FString(Default); };
	// the words from From on, as one text (a value with spaces)
	auto Rest = [&Words](int32 From) { return Words.Num() > From ? FString::Join(TArrayView<const FString>(Words).RightChop(From), TEXT(" ")) : FString(); };
	UE_LOGF(LogMwhSculpt, Display, "MWH step %ls", *Line);

	FStep Step;
	Step.Verb = Verb;
	Step.Start = FPlatformTime::Seconds();
	// the step starts, and ends once the face has settled this many frames later (RunScript)
	auto Begin = [this, &Step](int32 FramesAfter)
	{
		Step.FramesAfter = FramesAfter;
		ScriptStep = Step;
		return true;
	};
	if (Verb == TEXT("drag") || Verb == TEXT("blend") || Verb == TEXT("bodyblend") || Verb == TEXT("stroke") || Verb == TEXT("blendstroke") || Verb == TEXT("blendboth"))
	{
		Step.bBoth = Verb == TEXT("blendboth");
		Step.bPointer = Step.bBoth || Verb == TEXT("stroke") || Verb == TEXT("blendstroke");
		Step.bBlend = Verb != TEXT("drag") && Verb != TEXT("stroke");
		Step.bBody = Verb == TEXT("bodyblend");
		Step.Gizmo = FCString::Atoi(*Arg(1, TEXT("-1")));
		if (Step.bBlend ? Panel != EMwhPanel::Blend : Panel != EMwhPanel::Sculpt)
		{
			UE_LOGF(LogMwhSculpt, Warning, "MWH step skipped: %ls needs the %ls panel", *Verb, Step.bBlend ? TEXT("blend") : TEXT("sculpt"));
			return false;
		}
		// (the handle list is the face's, then the body's: a body region's handle is after the face's)
		Step.Handle = Step.Gizmo == INDEX_NONE || !Step.bBody ? Step.Gizmo : NumFaceHandles + Step.Gizmo;
		// a whole blend (every region) starts on any handle of its kind on screen, as the panel's Shift+drag does
		for (int32 Index = 0; Step.Gizmo == INDEX_NONE && Step.bBlend && Index < Handles.Num() && Step.Handle == INDEX_NONE; ++Index)
		{
			Step.Handle = Handles[Index].bVisible && Handles[Index].bBody == Step.bBody ? Index : INDEX_NONE;
		}
		if (!Handles.IsValidIndex(Step.Handle) || !Handles[Step.Handle].bVisible)
		{
			UE_LOGF(LogMwhSculpt, Warning, "MWH step skipped: handle %d is not on screen", Step.Gizmo);
			return false;
		}
		Step.From = Handles[Step.Handle].Screen;
		Step.To = Step.From + FVector2D(FCString::Atod(*Arg(2, TEXT("0"))), FCString::Atod(*Arg(3, TEXT("0")))) * UiScale;
		Step.Duration = FCString::Atod(*Arg(4, TEXT("1")));
		Step.HoldShot = Arg(5, TEXT(""));
		Step.Verb = TEXT("drag");
		if (Step.bBlend)
		{
			AskForBlendPresets();   // (as a press on the handle does)
		}
		ScriptStep = Step;
		return true;
	}
	if (Verb == TEXT("after"))
	{
		ScriptLater.Emplace(Step.Start + FCString::Atod(*Arg(1, TEXT("0"))), Rest(2));
		return false;
	}
	if (Verb == TEXT("wait"))
	{
		Step.Duration = FCString::Atod(*Arg(1, TEXT("1")));
		Step.FromValue = GetWorld() ? static_cast<float>(GetWorld()->GetTimeSeconds()) : 0.f;
		ScriptStep = Step;
		return true;
	}
	// --- the body: each step waits until the body has settled (its loading counts)
	if (Verb == TEXT("body"))
	{
		if (Face)
		{
			Face->LoadBody();
		}
		return Begin(2);
	}
	if (Verb == TEXT("bodyset"))
	{
		Step.Constraint = FindBodyConstraint(Arg(1, TEXT("")));
		if (!Face || !Face->GetBodyConstraints().IsValidIndex(Step.Constraint))
		{
			UE_LOGF(LogMwhSculpt, Warning, "MWH step skipped: no body measurement %ls", *Arg(1, TEXT("")));
			return false;
		}
		const FMwhBodyConstraint& C = Face->GetBodyConstraints()[Step.Constraint];
		Step.FromValue = C.bActive ? C.Target : C.Measured;
		Step.ToValue = FCString::Atof(*Arg(2, TEXT("0")));
		Step.Duration = FCString::Atod(*Arg(3, TEXT("1")));
		ScriptStep = Step;
		return true;
	}
	if (Verb == TEXT("bodypin") || Verb == TEXT("bodytype") || Verb == TEXT("bodyreset") || Verb == TEXT("bodydelta")
		|| Verb == TEXT("bodypreset") || Verb == TEXT("bodyranges"))
	{
		if (!Face || Face->GetBodyStatus() != AMwhLiveFace::EBodyStatus::Ready)
		{
			UE_LOGF(LogMwhSculpt, Warning, "MWH step skipped: %ls needs the body (mwh.body)", *Verb);
			return false;
		}
		if (Verb == TEXT("bodypin"))
		{
			PinBodyMeasurement(FindBodyConstraint(Arg(1, TEXT(""))), Arg(2, TEXT("1")) != TEXT("0"));
		}
		else if (Verb == TEXT("bodytype"))
		{
			const FString Name = Arg(1, TEXT("blendable")).ToLower();
			if (Name == TEXT("fit"))
			{
				Face->ParametricFitBody();
			}
			else
			{
				int32 Type = MwhBodyTypes::Blendable;
				for (int32 Index = 0; Index < MwhBodyTypes::NumFixed; ++Index)
				{
					Type = Name == MwhBodyTypes::FixedName(Index) ? Index : Type;
				}
				Face->SetBodyType(Type);
			}
		}
		else if (Verb == TEXT("bodyreset"))
		{
			Face->ResetBody();
		}
		else if (Verb == TEXT("bodydelta"))
		{
			const float Delta = FCString::Atof(*Arg(1, TEXT("1")));
			const int32 Steps = FCString::Atoi(*Arg(2, TEXT("0")));
			if (Steps > 0)
			{
				// (as the slider: pressed, moved in this many steps, let go)
				const float From = Face->GetBodyGlobalDelta();
				Face->BeginBodyDelta();
				for (int32 Index = 1; Index <= Steps; ++Index)
				{
					Face->UpdateBodyDelta(FMath::Lerp(From, Delta, float(Index) / float(Steps)));
				}
				Face->EndBodyDelta();
			}
			else
			{
				Face->SetBodyGlobalDelta(Delta);
			}
		}
		else if (Verb == TEXT("bodypreset"))
		{
			const int32 Index = FindPreset(Arg(1, TEXT("")));
			if (Index == INDEX_NONE)
			{
				UE_LOGF(LogMwhSculpt, Warning, "MWH step skipped: no preset %ls", *Arg(1, TEXT("")));
				return false;
			}
			ApplyBodyPreset(Index);
		}
		else
		{
			Face->bScaleBodyRangesWithHeight = Arg(1, TEXT("1")) != TEXT("0");
			bBodyRangesUnlocked = Arg(2, TEXT("0")) != TEXT("0");
			Face->RefreshBody();
		}
		return Begin(2);
	}
	if (Verb == TEXT("anim"))
	{
		int32 Index = INDEX_NONE;
		const FString Name = Arg(1, TEXT("none")).Replace(TEXT("_"), TEXT(" "));
		const TArray<FString> Names = Face ? Face->GetAnimationNames() : TArray<FString>();
		for (int32 A = 0; A < Names.Num(); ++A)
		{
			Index = Names[A].Equals(Name, ESearchCase::IgnoreCase) ? A : Index;
		}
		if (Face)
		{
			Face->SetAnimationTime(Words.IsValidIndex(2) ? FCString::Atof(*Words[2]) : -1.f);
			Face->PlayAnimation(Index);
		}
		// a few frames for the pose to reach the renderer
		return Begin(10);
	}
	if (Verb == TEXT("frame"))
	{
		const FString What = Arg(1, TEXT("face")).ToLower();
		FrameCamera(What == TEXT("body"));
		// a bone of the body as it is posed now (an animation frame), close: the neck seam, a shoulder, a knee
		const bool bBodyPosed = Face && Face->BodyComponent && Face->BodyComponent->IsVisible();
		const FName Bone = What == TEXT("neck") ? FName(TEXT("neck_02")) : What == TEXT("bone") ? FName(*Arg(2, TEXT("neck_02"))) : NAME_None;
		if (Bone != NAME_None && Face)
		{
			const int32 Next = What == TEXT("bone") ? 3 : 2;
			Target = bBodyPosed && Face->BodyComponent->GetBoneIndex(Bone) != INDEX_NONE ? Face->BodyComponent->GetBoneLocation(Bone)
				: Face->GetFaceCenter() - FVector(0.0, 0.0, 16.0);
			Yaw = FCString::Atof(*Arg(Next, TEXT("60")));
			// (given for the 30-degree lens, as mwh.orbit)
			Distance = AtEditLensDistance(FCString::Atof(*Arg(Next + 1, TEXT("55"))));
			Pitch = 0.f;
		}
		return Begin(3);
	}
	// --- the rig and the preview: each step waits until the face, the rig and what they fetch have settled
	if (Verb == TEXT("rig"))
	{
		if (Face)
		{
			const FString Tag = Arg(1, TEXT(""));
			Face->Rig(Tag == TEXT("-") ? FString() : Tag, Arg(2, TEXT("")), Arg(3, TEXT("")).Equals(TEXT("morph"), ESearchCase::IgnoreCase));
		}
		return Begin(3);
	}
	if (Verb == TEXT("preview"))
	{
		SetPanel(EMwhPanel::Preview);
		return Begin(10);
	}
	if (Verb == TEXT("clip"))
	{
		const AMwhLiveFace* ConstFace = Face;
		const UMwhAnimLibrary* Library = ConstFace ? ConstFace->GetAnimLibrary() : nullptr;
		const FString Name = Arg(1, TEXT("none"));
		const int32 Index = Library ? Library->Find(Name) : INDEX_NONE;
		if (Face)
		{
			if (Index == INDEX_NONE && !Name.Equals(TEXT("none"), ESearchCase::IgnoreCase))
			{
				UE_LOGF(LogMwhSculpt, Warning, "MWH step skipped: no preview clip %ls (mwh.preview first)", *Name);
				return false;
			}
			const bool bPeak = Words.IsValidIndex(2) && Words[2].Equals(TEXT("peak"), ESearchCase::IgnoreCase);
			Face->SetAnimationTime(Words.IsValidIndex(2) && !bPeak ? FCString::Atof(*Words[2]) : -1.f);
			if (bPeak)
			{
				Face->HoldPreviewAtPeak();
			}
			Face->PlayPreviewClip(Index);
		}
		// a few frames for the pose to reach the renderer
		return Begin(10);
	}
	if (Verb == TEXT("env"))
	{
		const int32 Index = UMwhStageSubsystem::FindEnvironment(Arg(1, TEXT("Studio")));
		if (Index == INDEX_NONE)
		{
			UE_LOGF(LogMwhSculpt, Warning, "MWH step skipped: no environment %ls", *Arg(1, TEXT("")));
			return false;
		}
		SetEnvironment(Index);
		// the sky light's capture and the shadow maps settle over a few frames
		return Begin(20);
	}
	if (Verb == TEXT("settle"))
	{
		return Begin(10);
	}
	if (Verb == TEXT("click"))
	{
		// (the tiles' own handlers; the next step comes at once, whatever this one has to fetch)
		const FString What = Arg(1, TEXT("")).ToLower(), Name = Arg(2, TEXT("none"));
		const FString Item = Name.Equals(TEXT("none"), ESearchCase::IgnoreCase) ? FString() : Name;
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_CLICK %s %s"), *What, *Name));
		if (What == TEXT("preset"))
		{
			const int32 Index = FindPreset(Name);
			if (Index != INDEX_NONE)
			{
				ApplyPreset(Index);
			}
		}
		else if (What == TEXT("outfit"))
		{
			WearItem(INDEX_NONE, Item, /*bToggle*/ true);
		}
		else if (What == TEXT("presetoutfit"))
		{
			WearPresetOutfit(Name);
		}
		else if (What == TEXT("body"))
		{
			// (a fixed body's tile; mwh.bodytype sets the type past it, with no Undo step)
			for (int32 Fixed = 0; Fixed < MwhBodyTypes::NumFixed; ++Fixed)
			{
				if (Name.Equals(MwhBodyTypes::FixedName(Fixed), ESearchCase::IgnoreCase))
				{
					PickFixedBody(Fixed);
				}
			}
		}
		else if (Face && What == TEXT("play"))
		{
			// (Rig & Animate's Play while nothing plays)
			Face->PlayPickedClips();
		}
		else if (Face && (What == TEXT("faceclip") || What == TEXT("bodyclip")))
		{
			// (its Face Animation and Body Animation lists)
			const AMwhLiveFace* ConstFace = Face;
			const UMwhAnimLibrary* Library = ConstFace->GetAnimLibrary();
			const int32 Clip = Library ? Library->Find(Name) : INDEX_NONE;
			const bool bFacePart = What == TEXT("faceclip");
			if (Clip == INDEX_NONE)
			{
				Face->NotePreviewStopped();   // (as the None tile does)
			}
			Face->SetAnimationTime(-1.f);
			Face->PlayPreviewClips(bFacePart ? Clip : Face->GetPickedFaceClip(), bFacePart ? Face->GetPickedBodyClip() : Clip);
		}
		else if (const int32 Slot = MwhWardrobe::SlotFromName(What); Slot != INDEX_NONE)
		{
			WearItem(Slot, Item);
		}
		return false;
	}
	// --- hair and clothing: each step waits until what it puts on is fetched, bound (or fitted) and on screen
	if (Verb == TEXT("groom") || Verb == TEXT("outfit") || Verb == TEXT("outfitsize") || Verb == TEXT("cards") || Verb == TEXT("wear") || Verb == TEXT("presetoutfit"))
	{
		if (!Face)
		{
			return false;
		}
		auto ItemName = [](const FString& Name) { return Name.Equals(TEXT("none"), ESearchCase::IgnoreCase) || Name == TEXT("-") ? FString() : Name; };
		if (Verb == TEXT("groom"))
		{
			const int32 Slot = MwhWardrobe::SlotFromName(Arg(1, TEXT("")));
			if (Slot == INDEX_NONE)
			{
				UE_LOGF(LogMwhSculpt, Warning, "MWH step skipped: no groom slot %ls (Hair, Eyebrows, Eyelashes, Beard, Mustache, Peachfuzz)", *Arg(1, TEXT("")));
				return false;
			}
			WearItem(Slot, ItemName(Arg(2, TEXT("none"))));
		}
		else if (Verb == TEXT("outfit"))
		{
			// (worn by the wardrobe's rules: a top keeps the bottom, a full outfit replaces both; "none" takes every garment and the Sports Set off;
			// "-<item>" takes that one off)
			const FString Item = ItemName(Arg(1, TEXT("none")));
			if (Item.StartsWith(TEXT("-")))
			{
				TakeOffOutfit(Item.RightChop(1));
			}
			else
			{
				WearItem(INDEX_NONE, Item);
			}
			if (Words.IsValidIndex(2) && !Item.IsEmpty())
			{
				Face->SetOutfitSize(ItemName(Words[2]).Equals(TEXT("auto"), ESearchCase::IgnoreCase) ? FString() : ItemName(Words[2]), Item);
			}
		}
		else if (Verb == TEXT("presetoutfit"))
		{
			if (!WearPresetOutfit(Arg(1, TEXT(""))))
			{
				UE_LOGF(LogMwhSculpt, Warning, "MWH step skipped: no legacy preset outfit %ls", *Arg(1, TEXT("")));
				return false;
			}
		}
		else if (Verb == TEXT("outfitsize"))
		{
			// (outfitsize <size|auto> [item]: the top's layer's garment without an item)
			const FString Size = ItemName(Arg(1, TEXT("auto")));
			Face->SetOutfitSize(Size.Equals(TEXT("auto"), ESearchCase::IgnoreCase) ? FString() : Size, Arg(2, TEXT("")));
		}
		else if (Verb == TEXT("cards"))
		{
			Face->SetAlwaysUseHairCards(Arg(1, TEXT("1")) != TEXT("0"));
		}
		else
		{
			// wear <slot|outfit> <param> <value>: an instance value (a number, 0/1, or a colour (R=.. G=.. B=.. A=..))
			// (outfit or top: the top's layer, bottom, shoes, outer: the other garment layers)
			const FString Worn = Arg(1, TEXT(""));
			const int32 Slot = Worn.Equals(TEXT("outfit"), ESearchCase::IgnoreCase) || Worn.Equals(TEXT("top"), ESearchCase::IgnoreCase) ? AMwhLiveFace::MwhLiveOutfitSlot(MwhWardrobe::LayerTop)
				: Worn.Equals(TEXT("bottom"), ESearchCase::IgnoreCase) ? AMwhLiveFace::MwhLiveOutfitSlot(MwhWardrobe::LayerBottom)
				: Worn.Equals(TEXT("shoes"), ESearchCase::IgnoreCase) ? AMwhLiveFace::MwhLiveOutfitSlot(MwhWardrobe::LayerShoes)
				: Worn.Equals(TEXT("outer"), ESearchCase::IgnoreCase) ? AMwhLiveFace::MwhLiveOutfitSlot(MwhWardrobe::LayerOuter) : MwhWardrobe::SlotFromName(Worn);
			FMwhParamValue Value;
			// (a parameter's name with spaces, "Color 1", is written with underscores in a script, where a space ends a word)
			const FString ParamName = Arg(2, TEXT(""));
			if (!Face->GetWornParam(Slot, FName(*ParamName), Value) && !Face->GetWornParam(Slot, FName(*ParamName.Replace(TEXT("_"), TEXT(" "))), Value))
			{
				UE_LOGF(LogMwhSculpt, Warning, "MWH step skipped: %ls has no worn parameter %ls", *Worn, *ParamName);
				return false;
			}
			const FString Text = Rest(3);
			if (Text.Equals(TEXT("default"), ESearchCase::IgnoreCase))
			{
				// (wear <slot|outfit> <param> default: the item's own value again, as the row's reset arrow in Details)
				FMwhParamValue Own;
				const bool bOwn = Face->GetWornDefault(Slot, Value.Name, Own);
				const FName One[] = { Value.Name };
				Face->ResetWornParams(Slot, One);
				Face->GetWornParam(Slot, Value.Name, Value);
				MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_WORN_RESET slot=%s param=%s has_default=%d scalar=%.4f default=%.4f color=%s default_color=%s"), *Worn, *Value.Name.ToString().Replace(TEXT(" "), TEXT("_")),
					bOwn ? 1 : 0, Value.Scalar, Own.Scalar, *Value.Color.ToFColor(true).ToHex(), *Own.Color.ToFColor(true).ToHex()));
				return Begin(10);
			}
			if (Text.StartsWith(TEXT("(")))
			{
				Value.Color.InitFromString(Text.Replace(TEXT("("), TEXT("")).Replace(TEXT(")"), TEXT("")));
			}
			else
			{
				Value.Scalar = FCString::Atof(*Text);
			}
			Face->SetWornParam(Slot, Value);
		}
		return Begin(10);
	}
	if ((Verb == TEXT("hide") || Verb == TEXT("search") || Verb == TEXT("wardrobetab") || Verb == TEXT("pick") || Verb == TEXT("wearpicked") || Verb == TEXT("takeoffpicked")
		|| Verb == TEXT("preparepicked") || Verb == TEXT("panelscroll") || Verb == TEXT("uiwhere")) && Face)
	{
		// the Creator's preview switches and the Wardrobe's search and picks, as the panel's controls do them
		if (Verb == TEXT("panelscroll"))
		{
			if (PanelWidget.IsValid())
			{
				PanelWidget->ScrollTo(FCString::Atof(*Arg(1, TEXT("0"))));
			}
		}
		else if (Verb == TEXT("hide"))
		{
			const bool bHide = Arg(2, TEXT("1")) != TEXT("0");
			Arg(1, TEXT("grooms")).Equals(TEXT("outfit"), ESearchCase::IgnoreCase) ? Face->SetOutfitHidden(bHide) : Face->SetGroomsHidden(bHide);
		}
		else if (PanelWidget.IsValid())
		{
			if (Verb == TEXT("search"))
			{
				const FString Text = Rest(1);
				PanelWidget->SetWardrobeSearch(Text == TEXT("-") ? FString() : Text);
			}
			else if (Verb == TEXT("wardrobetab"))
			{
				// (the Wardrobe's section: a groom slot's name, or outfits)
				const FString Section = Arg(1, TEXT("outfits"));
				PanelWidget->SetWardrobeSection(Section.Equals(TEXT("outfits"), ESearchCase::IgnoreCase) ? MwhWardrobe::NumGroomSlots : FMath::Max(0, MwhWardrobe::SlotFromName(Section)));
			}
			else if (Verb == TEXT("pick"))
			{
				const FString Section = Arg(1, TEXT(""));
				const FString Item = Arg(2, TEXT(""));
				PanelWidget->TogglePicked(Section.Equals(TEXT("outfit"), ESearchCase::IgnoreCase) ? MwhWardrobe::NumGroomSlots : MwhWardrobe::SlotFromName(Section),
					Item.Equals(TEXT("none"), ESearchCase::IgnoreCase) ? FString() : Item);
			}
			else if (Verb == TEXT("uiwhere"))
			{
				// (where the Wardrobe's tiles, headers and Accessory buttons are, for scripts that click as a visitor does)
				PanelWidget->LogWardrobeWidgets();
			}
			else if (Verb == TEXT("preparepicked"))
			{
				PanelWidget->PreparePicked(Arg(1, TEXT("1")) != TEXT("0"));
			}
			else
			{
				Verb == TEXT("wearpicked") ? PanelWidget->WearPicked() : PanelWidget->TakeOffPicked();
			}
		}
		return Begin(10);
	}
	if (Verb == TEXT("framing") && Face && (Arg(1, TEXT("")).ToLower() == TEXT("hairline") || Arg(1, TEXT("")).ToLower() == TEXT("eye")
		|| Arg(1, TEXT("")).ToLower() == TEXT("lips")))
	{
		// the Creator parity test's macros (Saved/Parity/spec.md 3.2), from the front with the Creator's lens: the hairline 50 cm
		// in front of the eyes, at 0.55 of the way from the eyes to the top of the head; the right eye and the lips 35 cm in front
		const FString What = Arg(1, TEXT("")).ToLower();
		const FVector Eyes = Face->GetEyesCenter();
		FVector At = Eyes + FVector(0.0, 50.0, 0.55 * (Face->GetHeadBounds().Max.Z - Eyes.Z));
		if (What == TEXT("eye") && Face->FaceComponent->GetBoneIndex(TEXT("FACIAL_R_Eye")) != INDEX_NONE)
		{
			const FVector Eye = Face->FaceComponent->GetBoneLocation(TEXT("FACIAL_R_Eye"));
			At = FVector(Eye.X, Eyes.Y + 35.0, Eye.Z);
		}
		else if (What == TEXT("lips") && Face->FaceComponent->GetBoneIndex(TEXT("FACIAL_C_LipUpper")) != INDEX_NONE)
		{
			const FVector Lips = (Face->FaceComponent->GetBoneLocation(TEXT("FACIAL_C_LipUpper")) + Face->FaceComponent->GetBoneLocation(TEXT("FACIAL_C_LipLower"))) * 0.5;
			At = FVector(Lips.X, Eyes.Y + 35.0, Lips.Z);
		}
		AbsoluteLocation = At;
		AbsoluteRotation = FRotator(0.0, -90.0, 0.0);
		FieldOfView = 18.0017f;
		bAbsoluteCamera = true;
		Yaw = 90.f;
		if (OrbitCamera)
		{
			OrbitCamera->GetCameraComponent()->SetFieldOfView(CanvasFov(FieldOfView));
		}
		UpdateCamera(0.f);
		UE_LOGF(LogMwhSculpt, Display, "MWH framing %ls camera=%ls", *What, *At.ToCompactString());
		return Begin(3);
	}
	if (Verb == TEXT("framing"))
	{
		const FString What = Arg(1, TEXT("face")).ToLower();
		FrameView(What == TEXT("upper") ? EMwhFraming::UpperBody : What == TEXT("body") ? EMwhFraming::Body : What == TEXT("far") ? EMwhFraming::Far
			: What == TEXT("hands") ? EMwhFraming::Hands : What == TEXT("feet") ? EMwhFraming::Feet : EMwhFraming::Face);
		return Begin(3);
	}
	if (Verb == TEXT("webcam"))
	{
		// webcam on|off|neutral|mirror 0|1|preview 0|1|brow <1 to 2>|status: the Rig & Animate panel's Webcam from a script (Docs/WEBCAM_ROUND.md); every call prints the status line
		const FString What = Arg(1, TEXT("status")).ToLower();
		if (What == TEXT("on"))
		{
			if (Face && !Face->IsRigReady())
			{
				Face->Rig();
			}
			MwhWebcam::Start();
		}
		else if (What == TEXT("off"))
		{
			MwhWebcam::Stop();
		}
		else if (What == TEXT("neutral"))
		{
			MwhWebcam::CaptureNeutral();
		}
		else if (What == TEXT("mirror"))
		{
			MwhWebcam::SetMirror(Arg(2, TEXT("1")) != TEXT("0"));
		}
		else if (What == TEXT("brow"))
		{
			MwhWebcam::SetBrowBoost(FCString::Atof(*Arg(2, TEXT("1"))));
		}
		else if (What == TEXT("preview"))
		{
			MwhWebcam::SetPreview(Arg(2, TEXT("1")) != TEXT("0"));
		}
		else if (What == TEXT("body"))
		{
			// webcam body 1|0: Full body or the face only (Docs/MOCAP_ROUND.md)
			MwhWebcam::SetBody(Arg(2, TEXT("1")) != TEXT("0"));
		}
		else if (What == TEXT("freeze"))
		{
			// the face held at the camera's latest frame, and the page's picture asked for (the frame's number tells which one it is)
			const FString Name = Arg(2, TEXT("webcam"));
			MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_WEBCAM_FREEZE name=%s frame=%d"), *Name, MwhWebcam::Freeze()));
			TakeShot(Name);
		}
		else if (What == TEXT("unfreeze"))
		{
			MwhWebcam::Unfreeze();
		}
		MwhPage::Line(MwhWebcam::StatusLine());
		return Begin(1);
	}
	if (Verb == TEXT("clipcsv"))
	{
		// clipcsv <clip> <file>: the face clip's control curves, one row per frame (Saved/MwhP2/<file>): what a test of the webcam compares with
		const UMwhAnimLibrary* Library = Face ? Face->GetAnimLibrary() : nullptr;
		const int32 Index = Library ? Library->Find(Arg(1, TEXT(""))) : INDEX_NONE;
		const UMwhFaceClip* Clip = Library && Library->Clips.IsValidIndex(Index) ? Library->Clips[Index].Face.LoadSynchronous() : nullptr;
		if (!Clip || Clip->NumFrames <= 0 || Clip->Values.Num() != Clip->NumFrames * Clip->Curves.Num())
		{
			UE_LOGF(LogMwhSculpt, Display, "UE_RUN MWH_CLIPCSV clip=%ls none (no face clip)", *Arg(1, TEXT("")));
		}
		else
		{
			const int32 NumCurves = Clip->Curves.Num();
			FString Csv = TEXT("frame,time");
			for (const FName& Curve : Clip->Curves)
			{
				Csv += TEXT(",") + Curve.ToString();
			}
			Csv += TEXT("\n");
			for (int32 Frame = 0; Frame < Clip->NumFrames; ++Frame)
			{
				Csv += FString::Printf(TEXT("%d,%.5f"), Frame, double(Frame) / double(Clip->FrameRate));
				for (int32 Curve = 0; Curve < NumCurves; ++Curve)
				{
					Csv += FString::Printf(TEXT(",%.5f"), double(Clip->Values[int64(Frame) * NumCurves + Curve]) / 65535.0);
				}
				Csv += TEXT("\n");
			}
			const FString Path = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("MwhP2") / Arg(2, TEXT("clip.csv")));
			const bool bOk = FFileHelper::SaveStringToFile(Csv, *Path);
			UE_LOGF(LogMwhSculpt, Display, "UE_RUN MWH_CLIPCSV clip=%ls frames=%d fps=%.2f controls=%d ok=%d file=%ls", *Arg(1, TEXT("")), Clip->NumFrames, Clip->FrameRate, NumCurves, bOk ? 1 : 0, *Path);
		}
		return Begin(1);
	}
	if (Verb == TEXT("clipscan"))
	{
		if (Face)
		{
			TArray<FString> Wanted;
			for (int32 Index = 2; Index < Words.Num(); ++Index)
			{
				Wanted.Add(Words[Index]);
			}
			Face->ScanClipControls(Arg(1, TEXT("")), Wanted);
		}
		return Begin(1);
	}
	if (Verb == TEXT("rigpack"))
	{
		// rigpack <name> <rig DNA|legacy:<Bridge DNA>> [out file]: the face's baked rig (Docs/RIG_ROUND.md), as the game reads it when it rigs the unedited preset
		FString Report;
		const FString Name = Arg(1, TEXT(""));
		FString Out = Arg(3, TEXT(""));
		if (Out.IsEmpty())
		{
			FString Safe;
			for (const TCHAR C : Name)
			{
				Safe.AppendChar(FChar::IsAlnum(C) || C == TEXT('-') || C == TEXT('(') || C == TEXT(')') ? C : TEXT('_'));
			}
			Out = FPaths::ConvertRelativePathToFull(FPaths::ProjectContentDir() / TEXT("MwhRig/Packs") / (Safe + TEXT(".mwhrig")));
		}
		const bool bOk = Face && Face->BuildRigPack(Name, Arg(2, TEXT("")), Out, Report);
		UE_LOGF(LogMwhSculpt, Display, "UE_RUN MWH_RIGPACK name=%ls ok=%d %ls", *Name, bOk ? 1 : 0, *Report);
		return Begin(1);
	}
	if (Verb == TEXT("facedump"))
	{
		FString Report;
		const bool bOk = Face && Face->DumpSkinnedFace(Arg(1, TEXT("face")), Arg(2, TEXT("")) == TEXT("info"), Report);
		UE_LOGF(LogMwhSculpt, Display, "UE_RUN MWH_FACEDUMP tag=%ls ok=%d %ls", *Arg(1, TEXT("face")), bOk ? 1 : 0, *Report);
		return Begin(1);
	}
	if (Verb == TEXT("groomdump"))
	{
		// the strands' deformed points of every groom whose asset name has the word, read back (checks of the lashes; MwhGroomBinding.h)
		const FString Tag = Arg(1, TEXT("groom"));
		const FString Word = Arg(2, TEXT("Eyelash"));
		FString Report;
		const FString Dir = FPaths::ProjectSavedDir() / TEXT("MwhRig");
		IFileManager::Get().MakeDirectory(*Dir, true);
		for (TObjectIterator<UGroomComponent> It; It; ++It)
		{
			UGroomComponent* Groom = *It;
			if (!Groom || Groom->GetWorld() != GetWorld() || !Groom->GroomAsset || !Groom->GroomAsset->GetName().Contains(Word))
			{
				continue;
			}
			FString One;
			const bool bOk = MwhGroomBinding::DumpStrandPoints(Groom, Dir / (Tag + TEXT("_") + Groom->GroomAsset->GetName()), One);
			Report += FString::Printf(TEXT("%ls ok=%d %ls "), *Groom->GroomAsset->GetName(), bOk ? 1 : 0, *One);
		}
		UE_LOGF(LogMwhSculpt, Display, "UE_RUN MWH_GROOMDUMP tag=%ls %ls", *Tag, *Report);
		return Begin(1);
	}
	if (Verb == TEXT("dnastats"))
	{
		const TSharedPtr<IDNAReader> Dna = MwhRigTools::ReadAll(Arg(1, TEXT("")));
		if (!Dna)
		{
			UE_LOGF(LogMwhSculpt, Display, "UE_RUN MWH_DNASTATS file=%ls unreadable", *Arg(1, TEXT("")));
		}
		else
		{
			for (const FString& Text : MwhRigTools::DescribeDna(*Dna))
			{
				UE_LOGF(LogMwhSculpt, Display, "UE_RUN MWH_DNASTATS %ls", *Text);
			}
			if (Words.IsValidIndex(2))
			{
				const bool bWritten = MwhRigTools::DumpJointValues(*Dna, Words[2]);   // (not inside a log line: Shipping leaves those out)
				MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_DNASTATS joint values written=%d to %s"), bWritten ? 1 : 0, *Words[2]));
			}
		}
		return Begin(1);
	}
	if (Verb == TEXT("pause") || Verb == TEXT("turntable") || Verb == TEXT("correctives") || Verb == TEXT("rigstats"))
	{
		if (Face && Verb == TEXT("pause"))
		{
			Face->SetAnimationPaused(Arg(1, TEXT("1")) != TEXT("0"));
		}
		else if (Face && Verb == TEXT("turntable"))
		{
			Face->SetTurntable(FCString::Atof(*Arg(1, TEXT("0"))));
		}
		else if (Verb == TEXT("correctives"))
		{
			if (IConsoleVariable* Var = IConsoleManager::Get().FindConsoleVariable(TEXT("mwh.Body.Correctives")))
			{
				Var->Set(Arg(1, TEXT("1")) != TEXT("0"), ECVF_SetByConsole);
			}
			UE_LOGF(LogMwhSculpt, Display, "UE_RUN MWH_CORRECTIVES %d", AMwhLiveFace::AreCorrectivesOn() ? 1 : 0);
		}
		else if (Face)
		{
			Face->LogRigStats(Arg(1, TEXT("rig")));
		}
		return Begin(3);
	}
	if (Verb == TEXT("record"))
	{
		// record <name> <seconds> [every]: natively the frames of that many seconds of game time (60 per second), one in every
		// [every], as Saved/MwhP2/shots/<name>_0000.png...; in the browser the same frames as Saved/MwhP2/rec/<name>_0000.jpg...
		// (BeginWebRecording: read back within their frame; the web target has no fixed time step)
		Step.Tag = Arg(1, TEXT("rec"));
		Step.Duration = FCString::Atod(*Arg(2, TEXT("8")));
		Step.Gizmo = FMath::Max(1, FCString::Atoi(*Arg(3, TEXT("1"))));
		Step.NextPick = 0;
		Step.FromValue = GetWorld() ? float(GetWorld()->GetTimeSeconds()) : 0.f;
		// [clip]: a preview clip played before (loaded, the face rigged) restarted from its start in this frame: frame 0 is its time 0
		const AMwhLiveFace* ConstFace = Face;
		const UMwhAnimLibrary* Library = ConstFace ? ConstFace->GetAnimLibrary() : nullptr;
		const int32 Clip = Words.IsValidIndex(4) && Library ? Library->Find(Words[4]) : INDEX_NONE;
		if (Clip != INDEX_NONE && Face)
		{
			// [start]: from that time of the clip, playing on (the clip played before: it starts within this frame)
			const float From = Words.IsValidIndex(5) ? FCString::Atof(*Words[5]) : -1.f;
			Face->SetAnimationTime(From);
			Face->PlayPreviewClip(Clip);
			Face->SetAnimationTime(-1.f);
			// (with mwh.Trace.Solvers on, the solvers start from rest on the clip this recording starts)
			Face->StartSolverTrace();
		}
		if (MwhSculpt::IsWebPlatform() || MwhPatchCount::IsOn())
		{
			BeginWebRecording();
		}
		UE_LOGF(LogMwhSculpt, Display, "UE_RUN MWH_RECORD_START tag=%ls seconds=%.2f every=%d clip=%ls", *Step.Tag, Step.Duration, Step.Gizmo,
			Clip != INDEX_NONE ? *Words[4] : TEXT("none"));
		ScriptStep = Step;
		return true;
	}
	if (Verb == TEXT("hairsim"))
	{
		// hairsim [tag]: each worn groom's simulation in the log (UE_RUN MWH_HAIRSIM); natively in an editor build Epic's solver is
		// compiled first (a capture of simulated hair waits for it); the step ends once every simulated groom's solver runs
		if (Face)
		{
			Face->LogHairSim(Arg(1, TEXT("hairsim")), /*bWaitForCompile*/ true);
		}
		return Begin(10);
	}
	if (Verb == TEXT("animrate"))
	{
		// animrate <rate>: the preview clip's play rate (the Play Rate box's: 0.05 to 10; negative plays backwards)
		if (Face)
		{
			Face->SetAnimationRate(FCString::Atof(*Arg(1, TEXT("1"))));
		}
		return Begin(1);
	}
	if (Verb == TEXT("hop"))
	{
		// hop [height cm] [air s] [pelvis|root] [crouch cm]: a test of vertical body motion (a crouch, a push-off, a ballistic flight, a landing),
		// whatever clip plays going on under it
		if (Face)
		{
			Face->StartHop(FCString::Atof(*Arg(1, TEXT("40"))), FCString::Atof(*Arg(2, TEXT("0.57"))), Arg(3, TEXT("pelvis")).ToLower().StartsWith(TEXT("r")) ? 0 : 1,
				FCString::Atof(*Arg(4, TEXT("12"))));
		}
		return Begin(1);
	}
	if (Verb == TEXT("waitframes"))
	{
		// waitframes <n>: goes on that many frames later: on a fixed step n / fps seconds of the game's time, whatever the machine's speed (mwh.wait counts real seconds)
		return Begin(FMath::Clamp(FCString::Atoi(*Arg(1, TEXT("60"))), 1, 1000000));
	}
	if (Verb == TEXT("hairrestart"))
	{
		// hairrestart: a test: every simulated groom starts again from its groomed shape
		if (Face)
		{
			Face->RestartHairSims();
		}
		return Begin(1);
	}
	if (Verb == TEXT("headturn"))
	{
		// headturn [yaw] [nod] [tilt] [seconds] [hold s] [back 0|1]: a test of the hair's motion: the head alone turned, held and, with back, turned back
		if (Face)
		{
			Face->StartHeadTurn(FCString::Atof(*Arg(1, TEXT("60"))), FCString::Atof(*Arg(2, TEXT("0"))), FCString::Atof(*Arg(3, TEXT("0"))), FCString::Atof(*Arg(4, TEXT("0.45"))),
				FCString::Atof(*Arg(5, TEXT("0"))), FCString::Atoi(*Arg(6, TEXT("0"))) != 0);
		}
		return Begin(1);
	}
	if (Verb == TEXT("reach") || Verb == TEXT("sec"))
	{
		// reach <l|r> <region> [press cm] [in s] [hold s] [out s]: a test of the limb fix, a palm brought onto a soft region (the
		// MwhSecondary lab's); sec [tag]: the secondary motion's state (regions, colliders, the limb fix), in every configuration
		if (Face && Verb == TEXT("reach"))
		{
			Face->StartReach(Arg(1, TEXT("l")).ToLower().StartsWith(TEXT("r")) ? 1 : 0, FName(*Arg(2, TEXT("belly"))), FCString::Atof(*Arg(3, TEXT("2.5"))),
				FCString::Atof(*Arg(4, TEXT("0.6"))), FCString::Atof(*Arg(5, TEXT("1.6"))), FCString::Atof(*Arg(6, TEXT("0.5"))));
		}
		else if (Face)
		{
			Face->LogSecondary(Arg(1, TEXT("sec")));
		}
		return Begin(1);
	}
	if (Verb == TEXT("fps") || Verb == TEXT("tonesweep"))
	{
		Step.Duration = FCString::Atod(*Arg(1, TEXT("5")));
		Step.Tag = Arg(2, *Verb);
		ScriptStep = Step;
		return true;
	}
	if (Verb == TEXT("shot"))
	{
		// let temporal AA settle on the new shape first
		Step.FramesAfter = 30;
		Step.Gizmo = 0;
		Step.Duration = 1.5;
		Step.To.X = 0.0;
		ScriptStep = Step;
		ScriptStep->Verb = TEXT("shot ") + Arg(1, TEXT("shot"));
		return true;
	}
	if (Verb == TEXT("picks") && Face)
	{
		// picks <slot|outfit|preset> <seconds apart> <item> <item> ...: tiles clicked in quick succession; the step ends once the last is on
		Step.Slot = Arg(1, TEXT("")).Equals(TEXT("outfit"), ESearchCase::IgnoreCase) ? INDEX_NONE : MwhWardrobe::SlotFromName(Arg(1, TEXT("")));
		Step.bPresetPicks = Arg(1, TEXT("")).Equals(TEXT("preset"), ESearchCase::IgnoreCase);
		Step.Duration = FCString::Atof(*Arg(2, TEXT("0.3")));
		for (int32 Index = 3; Index < Words.Num(); ++Index)
		{
			Step.Picks.Add(Words[Index]);
		}
		Step.Tag = FString::Join(Step.Picks, TEXT(","));
		ScriptStep = Step;
		return true;
	}
	if (Verb == TEXT("exec"))
	{
		const FString Command = Rest(1);
		if (GEngine && !Command.IsEmpty())
		{
#if UE_BUILD_SHIPPING
			// The page's address can carry a script (?mwhrun=): in a build for visitors a link must not run any console command (quit,
			// open, ...). Only a console variable is set here, as a test run needs for its settings
			const FString Name = Command.Left(Command.Find(TEXT(" ")) == INDEX_NONE ? Command.Len() : Command.Find(TEXT(" ")));
			if (!IConsoleManager::Get().FindConsoleVariable(*Name))
			{
				MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_EXEC_REFUSED %s (not a console variable)"), *Name));
				return Begin(1);
			}
#endif
			GEngine->Exec(GetWorld(), *Command);
		}
		return Begin(10);
	}
	if (Verb == TEXT("animmaps"))
	{
		// the face's animated maps (the Creator's wrinkle maps) and their weights on the skin now (the rig's mask multipliers)
		const UMwhFaceAppearance* Appearance = Face ? Face->GetAppearance() : nullptr;
		UE_LOGF(LogMwhSculpt, Display, "UE_RUN MWH_ANIMATED_WEIGHTS tag=%ls %ls", *Arg(1, TEXT("-")),
			Appearance ? *Appearance->DescribeAnimatedMapWeights() : TEXT("no appearance"));
		return Begin(1);
	}
	if (Verb == TEXT("lightrotation"))
	{
		if (UMwhStageSubsystem* Stage = GetStage())
		{
			Stage->SetLightRotation(FCString::Atof(*Arg(1, TEXT("0"))));
		}
		return Begin(5);
	}
	if (Verb == TEXT("camera"))
	{
		// camera <x> <y> <z> <pitch> <yaw> <roll> <horizontal fov>: a world camera, as a Creator capture recorded it (the
		// MetaHuman stands at the origin facing +Y, as in the Creator); the light rig follows its yaw as it follows the orbit
		AbsoluteLocation = FVector(FCString::Atod(*Arg(1, TEXT("0"))), FCString::Atod(*Arg(2, TEXT("150"))), FCString::Atod(*Arg(3, TEXT("160"))));
		AbsoluteRotation = FRotator(FCString::Atof(*Arg(4, TEXT("0"))), FCString::Atof(*Arg(5, TEXT("-90"))), FCString::Atof(*Arg(6, TEXT("0"))));
		FieldOfView = FCString::Atof(*Arg(7, TEXT("18.0017")));
		bAbsoluteCamera = true;
		// (the orbit's yaw 90 is the front camera, whose own yaw is -90)
		Yaw = AbsoluteRotation.Yaw + 180.f;
		if (OrbitCamera)
		{
			OrbitCamera->GetCameraComponent()->SetFieldOfView(CanvasFov(FieldOfView));
		}
		UpdateCamera(0.f);
		return Begin(3);
	}
	if (Verb == TEXT("orbit"))
	{
		// (the editing lens; the distance is given for the 30-degree lens the scripts were written with: the same picture at any lens)
		bAbsoluteCamera = false;
		FieldOfView = MwhSculpt::EditFov();
		if (OrbitCamera)
		{
			OrbitCamera->GetCameraComponent()->SetFieldOfView(CanvasFov(FieldOfView));
		}
		Yaw = FCString::Atof(*Arg(1, TEXT("90")));
		Pitch = FCString::Atof(*Arg(2, TEXT("0")));
		Distance = AtEditLensDistance(FCString::Atof(*Arg(3, TEXT("115"))));
		// (a point to turn round, world cm: a capture's target; the mouse then orbits round it)
		if (Words.Num() >= 7)
		{
			Target = FVector(FCString::Atod(*Words[4]), FCString::Atod(*Words[5]), FCString::Atod(*Words[6]));
		}
		return Begin(3);
	}
	if (Verb == TEXT("randomize") || Verb == TEXT("reset"))
	{
		if (Face)
		{
			Verb == TEXT("reset") ? ResetFace() : Face->Randomize(FCString::Atof(*Arg(1, TEXT("0.5"))));
		}
		ScriptStep = Step;
		return true;
	}
	if (Verb == TEXT("waitimport"))
	{
		Step.Constraint = ImportsFinished;
		Step.Duration = FCString::Atof(*Arg(1, TEXT("600")));
		ScriptStep = Step;
		return true;
	}
	if (Verb == TEXT("import") || Verb == TEXT("dnaapply") || Verb == TEXT("dnareplace") || Verb == TEXT("dnawholerig") || Verb == TEXT("templateapply") || Verb == TEXT("export") || Verb == TEXT("docdump") || Verb == TEXT("dnainfo") || Verb == TEXT("share") || Verb == TEXT("save")
		|| Verb == TEXT("name") || Verb == TEXT("newcharacter") || Verb == TEXT("mine") || Verb == TEXT("picture") || Verb == TEXT("compare") || Verb == TEXT("viewdump"))
	{
		if (RunIOVerb(Verb, Words))
		{
			return Begin(2);
		}
		return false;
	}
	if (Verb == TEXT("preset"))
	{
		const int32 Index = FindPreset(Arg(1, TEXT("")));
		if (Index == INDEX_NONE)
		{
			UE_LOGF(LogMwhSculpt, Warning, "MWH step skipped: no preset %ls", *Arg(1, TEXT("")));
			return false;
		}
		ApplyPreset(Index);
		return Begin(2);
	}
	if (Verb == TEXT("previewmaterial"))
	{
		const FString Name = Arg(1, TEXT("skin")).ToLower();
		SetPreviewMaterial(Name == TEXT("topology") ? EPreviewMaterial::Topology : Name == TEXT("clay") ? EPreviewMaterial::Clay : EPreviewMaterial::Skin);
		return Begin(2);
	}
	if (Verb == TEXT("ownmap"))
	{
		const FString What = Arg(1, TEXT("on"));
		const FString Path = Rest(2);
		const int32 Map = MwhSkinMaps::Find(What);
		FMwhFile File;
		File.Name = Path;
		if (What == TEXT("on") || What == TEXT("off"))
		{
			FMwhFaceLook L = GetLook();
			L.SkinSettings.TextureMaterialOverrides.bEnableTextureOverrides = What == TEXT("on");
			BeginEdit(TEXT("Enable Texture Overrides"));
			ChangeLook(L);
		}
		else if (Map != INDEX_NONE && Path == TEXT("none"))
		{
			ClearSkinMap(Map);
		}
		else if (Map != INDEX_NONE && FFileHelper::LoadFileToArray(File.Data, *Path))
		{
			SetSkinMap(Map, MoveTemp(File));
		}
		else
		{
			MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_STEP_WARNING ownmap: no map %s, or no file %s"), *What, *Path));
		}
		return Begin(2);
	}
	if (Verb == TEXT("set") || Verb == TEXT("look"))
	{
		// (a look is edited in the Creator's Skin, Eyes, Makeup and Head Model tools, which show the skin)
		ShowSkinMaterial();
		if (Verb == TEXT("set"))
		{
			// the value may contain spaces (a colour)
			SetLookField(Arg(1, TEXT("")), Rest(2));
		}
		else
		{
			FString Json;
			FMwhFaceLook L;
			if (FFileHelper::LoadFileToString(Json, *Arg(1, TEXT(""))) && FJsonObjectConverter::JsonObjectStringToUStruct(Json, &L))
			{
				ChangeLook(L);
			}
			else
			{
				UE_LOGF(LogMwhSculpt, Warning, "MWH look: cannot read %ls", *Arg(1, TEXT("")));
			}
		}
		return Begin(2);
	}
	if (Verb == TEXT("blendslots") || Verb == TEXT("bodyblendslots"))
	{
		for (int32 Slot = 0; Slot < 3; ++Slot)
		{
			const FString Name = Arg(Slot + 1, TEXT("-"));
			const int32 Preset = Name == TEXT("-") ? INDEX_NONE : FindPreset(Name);
			if (Preset == INDEX_NONE && Name != TEXT("-"))
			{
				MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_STEP_WARNING %s: no preset %s, slot %d stays empty"), *Verb, *Name, Slot + 1));
			}
			SetBlendSlot(Slot, Preset);
		}
		ScriptStep = Step;
		return true;
	}
	if (Verb == TEXT("blendto"))
	{
		const int32 Preset = FindPreset(Arg(1, TEXT("")));
		if (Preset == INDEX_NONE)
		{
			UE_LOGF(LogMwhSculpt, Warning, "MWH step skipped: no preset %ls", *Arg(1, TEXT("")));
			return false;
		}
		const FString Part = Arg(2, TEXT("both")).ToLower();
		BlendToPreset(Preset, Part == TEXT("head") ? EPresetPart::Head : Part == TEXT("body") ? EPresetPart::Body : EPresetPart::Both);
		// (while the first one's shapes are still being committed)
		const int32 Second = Words.IsValidIndex(3) ? FindPreset(Words[3]) : INDEX_NONE;
		if (Second != INDEX_NONE)
		{
			BlendToPreset(Second, EPresetPart::Both);
		}
		return Begin(2);
	}
	if (Verb == TEXT("blendoption"))
	{
		const FString Option = Arg(1, TEXT("both")).ToLower();
		BlendOption = Option == TEXT("proportions") ? 0 : Option == TEXT("features") ? 1 : 2;
	}
	else if (Verb == TEXT("bodyblendoption"))
	{
		const FString Option = Arg(1, TEXT("both")).ToLower();
		BodyBlendOption = Option == TEXT("skeleton") ? 0 : Option == TEXT("shape") ? 1 : 2;
	}
	else if (Verb == TEXT("measurements") && Face)
	{
		const TArray<FMwhBodyConstraint>& Constraints = Face->GetBodyConstraints();
		for (int32 Index = 0; Index < Constraints.Num(); ++Index)
		{
			const FMwhBodyConstraint& C = Constraints[Index];
			UE_LOGF(LogMwhSculpt, Display, "MWH measurement tag=%ls i=%d name=%ls pinned=%d target=%.3f measured=%.3f min=%.3f max=%.3f",
				*Arg(1, TEXT("body")), Index, *C.Name.ToString().Replace(TEXT(" "), TEXT("_")), C.bActive ? 1 : 0, C.Target, C.Measured, C.Min, C.Max);
		}
		UE_LOGF(LogMwhSculpt, Display, "UE_RUN MWH_MEASUREMENTS tag=%ls n=%d type=%ls delta=%.3f", *Arg(1, TEXT("body")), Constraints.Num(),
			MwhBodyTypes::FixedName(Face->GetBodyType()), Face->GetBodyGlobalDelta());
	}
	else if (Verb == TEXT("pacing"))
	{
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_PACING tag=%s %s"), *Arg(1, TEXT("pacing")), *MwhPage::FramePacingLine()));
	}
	else if (Verb == TEXT("bodydump") && Face)
	{
		Face->DumpBodyVertices(Arg(1, TEXT("body")));
	}
	else if (Verb == TEXT("facebodydump") && Face)
	{
		const FString File = Arg(1, TEXT(""));
		Face->WriteFaceBodyFile(File.IsEmpty() ? FPaths::ConvertRelativePathToFull(FPaths::ProjectContentDir() / Face->DefaultBodyFile) : File);
	}
	else if (Verb == TEXT("earlydump") && Face)
	{
		const TObjectPtr<UMwhFacePreset>* Preset = LoadedPresets.Find(AppliedPreset);
		if (Preset && *Preset && PresetLibrary && PresetLibrary->Names.IsValidIndex(AppliedPreset))
		{
			const FString File = Arg(1, TEXT(""));
			Face->WriteEarlyFile(**Preset, File.IsEmpty() ? AMwhLiveFace::EarlyFile(PresetLibrary->Names[AppliedPreset]) : File);
		}
		else
		{
			MwhPage::Line(TEXT("UE_RUN MWH_EARLY_FILE failed: no preset is on"));
		}
	}
	else if (Verb == TEXT("meshdump") && Face)
	{
		// the body and the face LOD0 meshes (positions, UV 0, triangles) for the underwear styles' masks (Tools/ux/underwear_masks.py)
		Face->DumpMeshes(Arg(1, TEXT("mesh")));
	}
	else if (Verb == TEXT("bodylook") && Face && Face->BodyAppearance)
	{
		const FString File = FPaths::ProjectSavedDir() / TEXT("MwhP3") / (Arg(1, TEXT("body")) + TEXT("_body_params.json"));
		const bool bWritten = Face->BodyAppearance->DumpParameters(File);
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_LOOKDUMP name=%s_body params=%d"), *Arg(1, TEXT("body")), bWritten ? 1 : 0));
	}
	else if (Verb == TEXT("seam") && Face)
	{
		Face->LogSeam(Arg(1, TEXT("seam")));
	}
	else if (Verb == TEXT("bones") && Face)
	{
		Face->LogBones(Arg(1, TEXT("bones")));
	}
	else if (Verb == TEXT("skinweights") && Face)
	{
		Face->LogSkinWeights(Arg(1, TEXT("weights")));
	}
	else if (Verb == TEXT("wardrobe") && Face)
	{
		Face->LogWardrobe(Arg(1, TEXT("wardrobe")));
	}
	else if (Verb == TEXT("outfitdump") && Face)
	{
		const bool bPosed = Arg(3, TEXT("")).Equals(TEXT("posed"), ESearchCase::IgnoreCase);
		if (Arg(2, TEXT("0")).Equals(TEXT("all"), ESearchCase::IgnoreCase))
		{
			// (every layer in the one frame: what lies over what)
			for (int32 Layer = 0; Layer < MwhWardrobe::NumOutfitLayers; ++Layer)
			{
				Face->DumpOutfit(FString::Printf(TEXT("%s_L%d"), *Arg(1, TEXT("outfit")), Layer), Layer, bPosed);
			}
		}
		else
		{
			Face->DumpOutfit(Arg(1, TEXT("outfit")), FCString::Atoi(*Arg(2, TEXT("0"))), bPosed);
		}
	}
	else if (Verb == TEXT("outfitposes") && Face)
	{
		if (Arg(1, TEXT("add")).Equals(TEXT("save"), ESearchCase::IgnoreCase))
		{
			Face->SaveOutfitPoses();
		}
		else
		{
			Face->AddOutfitPose(Arg(2, TEXT("pose")));
		}
	}
	else if (Verb == TEXT("outfitcheck") && Face)
	{
		Face->CheckOutfit(Arg(1, TEXT("outfit")), FCString::Atoi(*Arg(2, TEXT("0"))));
	}
	else if (Verb == TEXT("legacyref") && Face)
	{
		Face->ShowLegacyReference(Arg(1, TEXT("off")));
	}
	else if (Verb == TEXT("panel"))
	{
		const FString Name = Arg(1, TEXT("presets")).ToLower();
		const TPair<const TCHAR*, EMwhPanel> Names[] = { { TEXT("presets"), EMwhPanel::Presets }, { TEXT("blend"), EMwhPanel::Blend },
			{ TEXT("sculpt"), EMwhPanel::Sculpt }, { TEXT("headsculpt"), EMwhPanel::HeadSculpt }, { TEXT("teeth"), EMwhPanel::TeethEyelashes }, { TEXT("skin"), EMwhPanel::Skin },
			{ TEXT("eyes"), EMwhPanel::Eyes }, { TEXT("makeup"), EMwhPanel::Makeup }, { TEXT("teethmaterials"), EMwhPanel::MaterialsTeethEyelashes }, { TEXT("overrides"), EMwhPanel::MaterialsOverrides },
			{ TEXT("body"), EMwhPanel::Body }, { TEXT("bodyblend"), EMwhPanel::Blend }, { TEXT("bodyskin"), EMwhPanel::BodySkin },
			{ TEXT("preview"), EMwhPanel::Preview }, { TEXT("wardrobe"), EMwhPanel::Wardrobe }, { TEXT("costume"), EMwhPanel::Costume },
			{ TEXT("characters"), EMwhPanel::Characters }, { TEXT("import"), EMwhPanel::Import }, { TEXT("export"), EMwhPanel::Export }, { TEXT("exportdcc"), EMwhPanel::ExportDcc },
			{ TEXT("exportdna"), EMwhPanel::ExportDna }, { TEXT("exportgeometry"), EMwhPanel::ExportGeometry },
			{ TEXT("exportmaterials"), EMwhPanel::ExportMaterials } };
		for (const auto& N : Names)
		{
			if (Name == N.Key)
			{
				SetPanel(N.Value);
			}
		}
	}
	else if (Verb == TEXT("lookdump"))
	{
		DumpLook(Arg(1, TEXT("look")));
	}
	else if (Verb == TEXT("scenedump"))
	{
		const FString File = FPaths::ProjectSavedDir() / TEXT("MwhDumps") / (Arg(1, TEXT("scene")) + TEXT("_scene.json"));
		const bool bOk = MwhSceneDump::Write(GetWorld(), this, File);
		UE_LOGF(LogMwhSculpt, Display, "UE_RUN MWH_SCENEDUMP ok=%d file=%ls", bOk ? 1 : 0, *FPaths::ConvertRelativePathToFull(File));
	}
	else if (Verb == TEXT("streamall"))
	{
		// every texture of every visible mesh at full resolution for that long (the parity captures' "every used texture fully
		// streamed", the same natively and in the browser, where r.Streaming.FullyLoadUsedTextures sees no texture drawn)
		const float Seconds = FCString::Atof(*Arg(1, TEXT("600")));
		MwhStreaming::MarkDrawnTextures(GetWorld(), true);
		const int32 Components = MwhStreaming::PrestreamAll(GetWorld(), Seconds);
		UE_LOGF(LogMwhSculpt, Display, "UE_RUN MWH_STREAMALL components=%d seconds=%.0f", Components, Seconds);
	}
	else if (Verb == TEXT("lights"))
	{
		// (an A/B switch for the browser against native bisect: one setting on every light, or one light alone)
		const FString What = Arg(1, TEXT("")).ToLower();
		const FString Value = Arg(2, TEXT(""));
		TArray<FString> Changed;
		for (TActorIterator<AActor> It(GetWorld()); It; ++It)
		{
			TInlineComponentArray<ULightComponent*> Lights(*It);
			for (ULightComponent* Light : Lights)
			{
				if (What == TEXT("transmission"))
				{
					Light->SetTransmission(Value != TEXT("0"));
				}
				else if (What == TEXT("shadows"))
				{
					Light->SetCastShadows(Value != TEXT("0"));
				}
				else if (What == TEXT("solo"))
				{
					Light->SetVisibility(Value == TEXT("all") || It->GetActorNameOrLabel() == Value || It->GetName() == Value);
				}
				Changed.Add(FString::Printf(TEXT("%ls(%ls)"), *It->GetActorNameOrLabel(), Light->IsVisible() ? TEXT("on") : TEXT("off")));
			}
		}
		UE_LOGF(LogMwhSculpt, Display, "UE_RUN MWH_LIGHTS %ls %ls: %ls", *What, *Value, *FString::Join(Changed, TEXT(" ")));
	}
	else if (Verb == TEXT("quality"))
	{
		const FString What = Arg(1, TEXT("epic")).ToLower();
		SetQualityProfile(What == TEXT("high") ? 1 : What == TEXT("medium") ? 2 : 0);
	}
	else if (Verb == TEXT("viewmode"))
	{
		const FString What = Arg(1, TEXT("lit")).ToLower();
		SetViewMode(What == TEXT("unlit") ? 1 : What == TEXT("detail") ? 2 : What == TEXT("lighting") ? 3 : 0);
	}
	else if (Verb == TEXT("skindetail"))
	{
		// mwh.skindetail auto|2k|4k: the skin textures' choice (kept in the browser, as the menu's); then the state, now and at the end
		const FString What = Arg(1, TEXT("")).ToLower();
		if (!What.IsEmpty())
		{
			SetSkinDetail(What == TEXT("2k") ? 1 : What == TEXT("4k") ? 2 : 0);
		}
		const UMwhFaceAppearance* A = Face ? Face->GetAppearance() : nullptr;
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_SKINDETAIL choice=%d shown_4k=%d pending=%d index=%d why_not=%s"), GetSkinDetail(), A && A->IsShowing4k() ? 1 : 0,
			A && A->Is4kPending() ? 1 : 0, A ? A->GetShownTextureIndex() : -1, *GetSkin4kWhyNot()));
	}
	else if (Verb == TEXT("skinperf"))
	{
		const UMwhFaceAppearance* A = Face ? Face->GetAppearance() : nullptr;
		UE_LOGF(LogMwhSculpt, Display, "UE_RUN MWH_SKINPERF tag=%ls tone_update_ms=%.3f set_fetch_ms=%.1f shown_index=%d", *Arg(1, TEXT("skin")),
			A ? A->LastToneUpdateMs() : -1.0, A ? A->LastSetFetchMs() : -1.0, A ? A->GetShownTextureIndex() : -1);
	}
	else if (Verb == TEXT("reference") && Face && Face->GetAppearance())
	{
		const FString Path = Arg(1, TEXT("off"));
		UTexture2D* Albedo = Path == TEXT("off") ? nullptr : LoadObject<UTexture2D>(nullptr, *Path);
		Face->GetAppearance()->SetReferenceAlbedo(Albedo);
		UE_LOGF(LogMwhSculpt, Display, "MWH reference albedo %ls (%ls)", *Path, Albedo ? TEXT("loaded") : TEXT("off"));
		return Begin(5);
	}
	else if (Verb == TEXT("checksum") && Face)
	{
		Face->LogChecksum(Arg(1, TEXT("state")));
	}
	else if (Verb == TEXT("dump") && Face)
	{
		Face->DumpVertices(Arg(1, TEXT("vertices")));
	}
	else if (Verb == TEXT("stats") && Face)
	{
		Face->LogStats(Arg(1, TEXT("all")));
	}
	else if (Verb == TEXT("hud"))
	{
		bHudShown = Arg(1, TEXT("1")) != TEXT("0");
		if (PanelRoot.IsValid())
		{
			PanelRoot->SetVisibility(bHudShown ? EVisibility::SelfHitTestInvisible : EVisibility::Collapsed);
		}
		// (the viewport toolbar, the history buttons and the animation bar are the overlay too: a script's shot has none of them)
		if (ViewportBar.IsValid())
		{
			ViewportBar->SetVisibility(bHudShown ? EVisibility::SelfHitTestInvisible : EVisibility::Collapsed);
		}
	}
	else if (Verb == TEXT("symmetry"))
	{
		SetSymmetric(Arg(1, TEXT("1")) != TEXT("0"));
	}
	else if (Verb == TEXT("handles") && Face)
	{
		int32 SizeX = 0, SizeY = 0;
		GetViewportSize(SizeX, SizeY);
		UE_LOGF(LogMwhSculpt, Display, "MWH handles n=%d viewport=%dx%d camera yaw=%.2f pitch=%.2f distance=%.1f fov=%.3f canvas_fov=%.3f visible_width=%.0f shift=%.4f target=%.1f,%.1f,%.1f body=%d",
			Handles.Num(), SizeX, SizeY, ViewYaw, ViewPitch, ViewDistance, FieldOfView, CanvasFov(FieldOfView), VisibleWidth(), ViewCentreShift(),
			ViewTarget.X, ViewTarget.Y, ViewTarget.Z, Face->GetBodyStatus() == AMwhLiveFace::EBodyStatus::Ready ? 1 : 0);
		const TArray<FVector>& World = HandleWorldPositions();
		for (int32 Index = 0; Index < Handles.Num() && Index < World.Num(); ++Index)
		{
			const FVector P = World[Index];
			// kind and index of its own kind (mwh.blend takes a face handle's, mwh.bodyblend a body region's)
			const bool bBody = Handles[Index].bBody;
			const int32 Own = bBody ? Index - NumFaceHandles : Index;
			const FString Region = bBody && Face->GetBodyGizmoNames().IsValidIndex(Own) ? Face->GetBodyGizmoNames()[Own] : FString();
			UE_LOGF(LogMwhSculpt, Display, "MWH handle %d world=%.3f,%.3f,%.3f screen=%.1f,%.1f visible=%d radius=%.1f kind=%ls own=%d region=%ls label=%ls", Index, P.X, P.Y, P.Z,
				Handles[Index].Screen.X, Handles[Index].Screen.Y, Handles[Index].bVisible ? 1 : 0, Handles[Index].Radius, bBody ? TEXT("body") : TEXT("face"), Own,
				*Region, *GetHandleLabel(Index));
		}
	}
	else if (Verb == TEXT("done"))
	{
		MwhPage::Line(TEXT("UE_RUN MWH_TEST_DONE"));
	}
	else if (Verb == TEXT("undo") || Verb == TEXT("redo"))
	{
		// the history buttons' Undo and Redo (Ctrl+Z, Ctrl+Y)
		Verb == TEXT("undo") ? Undo() : Redo();
	}
	else if (Verb == TEXT("historygo"))
	{
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_HISTORY_LIST done=%d %s"), NumUndo(), *FString::Join(GetHistoryLabels(), TEXT(" | "))));
		GoToHistory(FCString::Atoi(*Arg(1, TEXT("0"))));
	}
	else if (Verb == TEXT("retry"))
	{
		// the Retry button of a failed download (S0)
		const FString Failure = GetFailureText();
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_FAILURE_SHOWN %s"), Failure.IsEmpty() ? TEXT("(none)") : *Failure));
		if (!Failure.IsEmpty())
		{
			RetryFailure();
		}
	}
	else if (Verb == TEXT("quit"))
	{
		FPlatformMisc::RequestExit(false, TEXT("mwh.quit"));
	}
	return false;
}

void AMwhSculptPlayerController::RunScriptLater()
{
	const double Now = FPlatformTime::Seconds();
	for (int32 Index = 0; Index < ScriptLater.Num();)
	{
		if (ScriptLater[Index].Key > Now)
		{
			++Index;
			continue;
		}
		const FString Line = ScriptLater[Index].Value;
		ScriptLater.RemoveAt(Index);
		// (the step at hand goes on: it waits for its own end, this line's work included where that keeps the face busy)
		TOptional<FStep> Held = MoveTemp(ScriptStep);
		ScriptStep.Reset();
		StartScriptStep(Line);
		if (Held.IsSet())
		{
			ScriptStep = MoveTemp(Held);
		}
	}
}

static int32 GMwhScriptGameWaits = 1;
static FAutoConsoleVariableRef CVarMwhScriptGameWaits(TEXT("mwh.Script.GameWaits"), GMwhScriptGameWaits,
	TEXT("A script's mwh.wait in a run at a fixed step: 1 by the game's clock (half as much again, and until nothing loads), 0 by the clock on the wall as in every other run"));

void AMwhSculptPlayerController::RunScript(float DeltaTime)
{
	RunScriptLater();
	AMwhLiveFace* Face = GetFace();
	if (!ScriptStep.IsSet())
	{
		if (Script.IsEmpty() || !Face)
		{
			return;
		}
		if (Face->GetStatus() == AMwhLiveFace::EStatus::Failed)
		{
			UE_LOGF(LogMwhSculpt, Error, "MWH script dropped: the face failed (%ls)", *Face->GetStatusText());
			Script.Reset();
			return;
		}
		// steps run against a settled face: nothing queued, nothing in flight, nothing being fetched, the handles on screen; no frame on its way to a
		// picture (a shot asked for in it would write no file) and no preset being made
		if (Face->IsBusy() || IsFetching() || QueuedPreset != INDEX_NONE || IsStartArriving() || Handles.Num() != HandleWorldPositions().Num() || bPicturePending || IsMakingPreset())
		{
			return;
		}
		const FString Line = Script[0];
		Script.RemoveAt(0);
		StartScriptStep(Line);
		return;
	}

	FStep& Step = *ScriptStep;
	const double Now = FPlatformTime::Seconds();
	// a drag that cannot start (empty blend slots, a body that never settles) is given up, so the run goes on instead of holding the machine
	constexpr double DragStartSeconds = 20.0;
	if ((Step.Verb == TEXT("drag") || Step.Verb == TEXT("bodyset")) && !Step.bDragStarted && Now - Step.Start > DragStartSeconds)
	{
		const FString Why = Step.bBlend && !HasBlendPreset() ? FString(TEXT("the blend slots are empty")) : Step.bBlend && !BlendPresetsReady()
			? FString(TEXT("a blend preset is still loading")) : Face ? Face->GetDragBlock() : FString(TEXT("no face"));
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_STEP_GAVE_UP %s after %.0f s: %s"), *Step.Verb, DragStartSeconds, *Why));
		bBodyMeasureWaits = false;
		ScriptStep.Reset();
		return;
	}
	if (Step.Verb == TEXT("drag"))
	{
		if (!Step.bDragStarted)
		{
			const int32 Handle = Step.Handle;
			if (Step.bBoth)
			{
				BlendBothEyes = EyesOnActor();   // (as OnLeftPressed)
			}
			const bool bStarted = Step.bBlend ? StartBlendDrag(Handle, Step.From, Step.bBoth || Step.Gizmo == INDEX_NONE, Step.bBoth) : StartHandleDrag(Step.Gizmo, Step.From);
			if (bStarted)
			{
				Step.bDragStarted = true;
				Step.Start = Now;
				if (Step.bPointer)
				{
					// (as OnLeftPressed leaves it; no button is down, so nothing ends it but the step)
					PressGizmo = Handle;
					bBlendDrag = Step.bBlend;
					PressStep = Step.bBlend ? TEXT("Blend") : TEXT("Head Transform");
					DragButton = FKey();
					Mode = EMode::Handle;
				}
			}
			return;
		}
		if (!Step.bReleased)
		{
			const double Alpha = Step.Duration > 0.0 ? FMath::Clamp((Now - Step.Start) / Step.Duration, 0.0, 1.0) : 1.0;
			const FVector2D Pixel = FMath::Lerp(Step.From, Step.To, Alpha);
			Step.bBlend ? MoveBlendDrag(Pixel) : MoveHandleDrag(Pixel);
			if (Step.bPointer)
			{
				ScriptPixel = Pixel;
				TakePressStep();
			}
			if (Alpha < 1.0)
			{
				return;
			}
			if (!Step.HoldShot.IsEmpty())
			{
				// hold the handle: once the last drag update is on screen and temporal AA has settled, shoot, then release
				if (Step.FramesAfter == 0 && Step.HoldUntil == 0.0)
				{
					if (Face && Face->HasWorkInFlight())
					{
						return;
					}
					Step.FramesAfter = 30;
					Step.HoldUntil = -1.0;
					return;
				}
				if (Step.FramesAfter > 0)
				{
					--Step.FramesAfter;
					if (Step.FramesAfter == 0)
					{
						TakeShot(Step.HoldShot);
						Step.HoldUntil = Now + 1.5;
					}
					return;
				}
				if (Now < Step.HoldUntil)
				{
					return;
				}
			}
			if (Step.bPointer)
			{
				// (none is held any more when a preset, an import or an Undo has let go of it)
				if (Mode == EMode::Handle)
				{
					EndPointerDrag();
				}
				ScriptPixel.Reset();
			}
			else
			{
				Step.bBlend ? EndBlendDrag() : EndHandleDrag();
			}
			Step.bReleased = true;
			return;
		}
		if (!Face || !Face->IsBusy())
		{
			ScriptStep.Reset();
		}
		return;
	}
	if (Step.Verb == TEXT("bodyset"))
	{
		// a measurement slider dragged from where it shows to the value, through the panel's own path
		if (!Step.bDragStarted)
		{
			if (BeginBodyMeasurement())
			{
				Step.bDragStarted = true;
				Step.Start = Now;
			}
			return;
		}
		if (!Step.bReleased)
		{
			const double Alpha = Step.Duration > 0.0 ? FMath::Clamp((Now - Step.Start) / Step.Duration, 0.0, 1.0) : 1.0;
			ChangeBodyMeasurement(Step.Constraint, Alpha >= 1.0 ? Step.ToValue : FMath::Lerp(Step.FromValue, Step.ToValue, float(Alpha)));
			if (Alpha < 1.0)
			{
				return;
			}
			EndBodyMeasurement();
			Step.bReleased = true;
			return;
		}
		if (!Face || !Face->IsBusy())
		{
			ScriptStep.Reset();
		}
		return;
	}
	if (Step.Verb.StartsWith(TEXT("shot ")))
	{
		if (Step.FramesAfter > 0)
		{
			--Step.FramesAfter;
			return;
		}
		if (Step.To.X == 0.0)
		{
			TakeShot(Step.Verb.RightChop(5));
			Step.To.X = 1.0;
			Step.Start = Now;
			return;
		}
		if (Now - Step.Start >= Step.Duration)
		{
			ScriptStep.Reset();
		}
		return;
	}
	if (Step.Verb == TEXT("picks"))
	{
		if (Step.NextPick < Step.Picks.Num())
		{
			if (Step.NextPick == 0 || Now - Step.LastPickAt >= Step.Duration)
			{
				const FString& Item = Step.Picks[Step.NextPick++];
				UE_LOGF(LogMwhSculpt, Display, "UE_RUN MWH_PICK index=%d item=%ls", Step.NextPick - 1, *Item);
				if (!Step.bPresetPicks)
				{
					WearItem(Step.Slot, Item.Equals(TEXT("none"), ESearchCase::IgnoreCase) ? FString() : Item);
				}
				else if (const int32 Preset = FindPreset(Item); Preset != INDEX_NONE)
				{
					ApplyPreset(Preset);
				}
				Step.LastPickAt = Now;
			}
			return;
		}
		if (Face && !Face->IsBusy() && !IsFetching() && QueuedPreset == INDEX_NONE)
		{
			UE_LOGF(LogMwhSculpt, Display, "UE_RUN MWH_PICKS picks=%d last=%ls last_pick_to_settled_ms=%.0f", Step.Picks.Num(), *Step.Picks.Last(),
				(Now - Step.LastPickAt) * 1000.0);
			ScriptStep.Reset();
		}
		return;
	}
	if (Step.Verb == TEXT("record"))
	{
		// natively one screenshot every Gizmo frames, taken within the frame as the game runs on (never paused: a paused world
		// stops the hair solvers); with a fixed time step (-UseFixedTimeStep -FPS=60) frame k is the same game time in every run
		const int32 Count = FMath::Max(1, int32(Step.Duration * 60.0 / Step.Gizmo + 0.5));
		if (Step.NextPick % Step.Gizmo == 0 && Step.NextPick < Count * Step.Gizmo)
		{
			if (!RecordShotHandle.IsValid())
			{
				const FString Path = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("MwhP2/shots") / FString::Printf(TEXT("%s_%04d.png"), *Step.Tag, Step.NextPick / Step.Gizmo));
				FScreenshotRequest::RequestScreenshot(Path, /*bInShowUI*/ true, /*bAddFilenameSuffix*/ false);
			}
			else
			{
				// (the delegate bound by BeginWebRecording writes it: the back buffer of this very frame)
				RecordShotPath = FPaths::ProjectSavedDir() / TEXT("MwhP2/rec") / FString::Printf(TEXT("%s_%04d.jpg"), *Step.Tag, Step.NextPick / Step.Gizmo);
				FScreenshotRequest::RequestScreenshot(/*bInShowUI*/ false);
				// (the web has no fixed time step: each frame's clip time, to pair the frames of two records by it)
				MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_RECORD_FRAME tag=%s frame=%d clip_s=%.4f"), *Step.Tag, Step.NextPick / Step.Gizmo,
					Face ? Face->GetAnimationTime() : 0.0));
			}
		}
		if (++Step.NextPick >= Count * Step.Gizmo)
		{
			// (in the browser the last frame asked for is read back after this tick: the step ends once it is written, or a
			// second later)
			if (RecordShotHandle.IsValid() && !RecordShotPath.IsEmpty() && Step.NextPick < Count * Step.Gizmo + 60)
			{
				return;
			}
			const int32 Written = RecordShotHandle.IsValid() ? RecordFramesWritten : Count;
			EndWebRecording();
			UE_LOGF(LogMwhSculpt, Display, "UE_RUN MWH_RECORD_DONE tag=%ls frames=%d game_s=%.3f wall_s=%.1f written=%d", *Step.Tag, Count,
				GetWorld() ? GetWorld()->GetTimeSeconds() - Step.FromValue : 0.0, Now - Step.Start, Written);
			ScriptStep.Reset();
		}
		return;
	}
	if (Step.Verb == TEXT("wait"))
	{
		// A run at a fixed step plays about three times faster than the clock on the wall. There a wait is over after its seconds of the game's time and half as many again, once nothing is
		// loaded, fitted, rigged or built any more and no line of mwh.after is left (those go by the clock). Every other run, and mwh.Script.GameWaits 0: its seconds by the clock
		const bool bPlayed = GMwhScriptGameWaits != 0 && FApp::UseFixedTimeStep() && Face && GetWorld() && GetWorld()->GetTimeSeconds() - Step.FromValue >= 1.5 * Step.Duration
			&& ScriptLater.IsEmpty() && !Face->IsBusy() && !IsFetching() && !Face->IsOutfitPending() && QueuedPreset == INDEX_NONE;
		if (bPlayed || Now - Step.Start >= Step.Duration)
		{
			ScriptStep.Reset();
		}
		return;
	}
	if (Step.Verb == TEXT("waitimport"))
	{
		// (a page test: the files are dropped by the browser's harness, not by the script) done once an import that began after this step
		// has finished, or after the seconds given
		if ((ImportsFinished > Step.Constraint && !IsImporting() && (!Face || !Face->IsBusy())) || Now - Step.Start >= Step.Duration)
		{
			ScriptStep.Reset();
		}
		return;
	}
	if (Step.Verb == TEXT("fps") || Step.Verb == TEXT("tonesweep"))
	{
		const double Elapsed = Now - Step.Start;
		if (!Step.bDragStarted)
		{
			Step.bDragStarted = true; // the first frame only starts the clock
		}
		else
		{
			Step.FrameMs.Add(double(FMwhPerf::Get().LastFrameMs()));
			float SolveMax = 0.f, SolveSum = 0.f, Game = 0.f, RenderWait = 0.f;
			int32 Quality = 0, Grooms = 0;
			if (Face)
			{
				Face->GetHairSimFrame(SolveMax, SolveSum, Game, Quality, Grooms, &RenderWait);
			}
			if (Grooms > 0)
			{
				Step.SimMaxMs.Add(SolveMax);
				Step.SimSumMs.Add(SolveSum);
				Step.SimGameMs.Add(Game);
				Step.SimRenderWaitMs.Add(RenderWait);
				Step.SimQuality = FMath::Max(Step.SimQuality, Quality);
				Step.SimGrooms = FMath::Max(Step.SimGrooms, Grooms);
			}
			if (Face)
			{
				// (zeros while the secondary motion is off: the frame's time beside them is the comparison)
				const FMwhSecondaryFrame Sec = Face->GetSecondaryFrame();
				Step.SecFleshMs.Add(Sec.FleshMs);
				Step.SecGameMs.Add(Sec.GameMs);
				Step.SecWaitMs.Add(Sec.WaitMs);
				Step.SecLimbMs.Add(Sec.LimbFixMs);
				Step.SecClothMs.Add(Sec.ClothMs);
				Step.SecClothParticles = FMath::Max(Step.SecClothParticles, Sec.ClothParticles);
				Step.SecMaxCm = FMath::Max(Step.SecMaxCm, Sec.MaxDisplacementCm);
				Step.bSecActive |= Sec.bActive;
			}
		}
		UMwhFaceAppearance* Appearance = Face ? Face->GetAppearance() : nullptr;
		if (Step.Verb == TEXT("tonesweep") && Appearance)
		{
			// the tone slider moving every frame: a loop over the picker
			const double Phase = 2.0 * PI * Elapsed / FMath::Max(1.0, Step.Duration);
			FMwhFaceLook L = GetLook();
			L.SkinSettings.Skin.U = float(0.5 + 0.45 * FMath::Sin(Phase));
			L.SkinSettings.Skin.V = float(0.5 + 0.45 * FMath::Cos(Phase));
			const double Before = FPlatformTime::Seconds();
			ChangeLook(L);
			Step.ToneMs.Add((FPlatformTime::Seconds() - Before) * 1000.0);
		}
		if (Elapsed < Step.Duration)
		{
			return;
		}
		auto Sorted = [](TArray<double> V) { V.Sort(); return V; };
		const TArray<double> F = Sorted(Step.FrameMs);
		const TArray<double> T = Sorted(Step.ToneMs);
		auto At = [](const TArray<double>& V, double P) { return V.IsEmpty() ? 0.0 : V[FMath::Clamp(int32(P * (V.Num() - 1) + 0.5), 0, V.Num() - 1)]; };
		// (a single long frame, a pipeline built at first use, hides in the median and the 5th percentile: the longest frame and the
		// frames over 50 ms count it)
		const int32 Hitches = Algo::CountIf(F, [](double Ms) { return Ms > 50.0; });
		UE_LOGF(LogMwhSculpt, Display, "UE_RUN MWH_FPS tag=%ls frames=%d frame_med_ms=%.2f frame_p95_ms=%.2f frame_max_ms=%.1f hitches_over_50ms=%d fps_med=%.1f fps_p5=%.1f tone_changes=%d tone_med_ms=%.3f tone_max_ms=%.3f",
			*Step.Tag, F.Num(), At(F, 0.5), At(F, 0.95), F.IsEmpty() ? 0.0 : F.Last(), Hitches, At(F, 0.5) > 0.0 ? 1000.0 / At(F, 0.5) : 0.0,
			At(F, 0.95) > 0.0 ? 1000.0 / At(F, 0.95) : 0.0, T.Num(), At(T, 0.5), T.IsEmpty() ? 0.0 : T.Last());
		{
			// the engine's own frame numbers in every configuration (a Shipping build has no log; MwhPerf.h): the ones Show Stats draws
			const FMwhPerfWindow Perf = FMwhPerf::Get().Window(Step.Duration);
			int32 CanvasX = 0, CanvasY = 0;
			GetViewportSize(CanvasX, CanvasY);
			MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_PERF tag=%s frames=%d fps=%.2f frame_ms=%.2f frame_p95_ms=%.2f frame_max_ms=%.1f game_ms=%.2f wait_ms=%.2f render_ms=%.2f gpu_ms=%.2f dynres=%d resolution_pct=%.1f canvas=%dx%d game_max_ms=%.1f render_max_ms=%.1f gpu_max_ms=%.1f seconds=%.1f of=%.1f"),
				*Step.Tag, Perf.Frames, Perf.Fps, Perf.FrameMs, Perf.FrameP95Ms, Perf.FrameMaxMs, Perf.GameMs, Perf.WaitMs, Perf.RenderMs, Perf.GpuMs,
				Perf.bDynamicResolution ? 1 : 0, Perf.Resolution * 100.0f, CanvasX, CanvasY, Perf.GameMaxMs, Perf.RenderMaxMs, Perf.GpuMaxMs, Perf.Seconds, Step.Duration));
		}
		if (Step.SimGrooms > 0)
		{
			const TArray<double> SMax = Sorted(Step.SimMaxMs), SSum = Sorted(Step.SimSumMs), SGame = Sorted(Step.SimGameMs), SWait = Sorted(Step.SimRenderWaitMs);
			// (render_wait: how long the render thread blocked on the solves before feeding them, summed over the grooms)
			UE_LOGF(LogMwhSculpt, Display, "UE_RUN MWH_FPS_HAIRSIM tag=%ls frames=%d grooms=%d solve_max_med_ms=%.2f solve_max_p95_ms=%.2f solve_sum_med_ms=%.2f solve_sum_p95_ms=%.2f game_med_ms=%.3f game_p95_ms=%.3f render_wait_med_ms=%.3f render_wait_p95_ms=%.3f render_wait_max_ms=%.3f quality_max=%d",
				*Step.Tag, SMax.Num(), Step.SimGrooms, At(SMax, 0.5), At(SMax, 0.95), At(SSum, 0.5), At(SSum, 0.95), At(SGame, 0.5), At(SGame, 0.95),
				At(SWait, 0.5), At(SWait, 0.95), SWait.IsEmpty() ? 0.0 : SWait.Last(), Step.SimQuality);
		}
		if (!Step.SecFleshMs.IsEmpty())
		{
			// the secondary motion against its budget (the lab's SECONDARY_MOTION.md 3.9), in every configuration (Shipping too):
			// the frame's median beside it
			const TArray<double> SF = Sorted(Step.SecFleshMs), SG = Sorted(Step.SecGameMs), SW = Sorted(Step.SecWaitMs), SL = Sorted(Step.SecLimbMs),
				SC = Sorted(Step.SecClothMs);
			MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_FPS_SEC tag=%s active=%d frames=%d frame_med_ms=%.2f frame_p95_ms=%.2f flesh_med_ms=%.3f flesh_p95_ms=%.3f flesh_max_ms=%.3f game_med_ms=%.3f game_p95_ms=%.3f wait_med_ms=%.3f wait_p95_ms=%.3f limbfix_med_ms=%.3f limbfix_p95_ms=%.3f limbfix_max_ms=%.3f cloth_med_ms=%.3f cloth_p95_ms=%.3f cloth_particles=%d tissue_max_cm=%.2f"),
				*Step.Tag, Step.bSecActive ? 1 : 0, SF.Num(), At(F, 0.5), At(F, 0.95), At(SF, 0.5), At(SF, 0.95), SF.Last(), At(SG, 0.5), At(SG, 0.95), At(SW, 0.5), At(SW, 0.95),
				At(SL, 0.5), At(SL, 0.95), SL.Last(), At(SC, 0.5), At(SC, 0.95), Step.SecClothParticles, Step.SecMaxCm));
		}
		if (Step.SimGrooms > 0)
		{
			const TArray<double> SMax = Sorted(Step.SimMaxMs);
			MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_FPS_HAIR tag=%s grooms=%d solve_max_med_ms=%.2f solve_max_p95_ms=%.2f quality_max=%d"), *Step.Tag,
				Step.SimGrooms, At(SMax, 0.5), At(SMax, 0.95), Step.SimQuality));
		}
		ScriptStep.Reset();
		return;
	}
	if (Step.FramesAfter > 0)
	{
		--Step.FramesAfter;
		return;
	}
	// randomize, reset, orbit, preset, set, look, blendslots, reference: done once the face has settled and nothing is fetched
	if (!Face || (!Face->IsBusy() && !IsFetching()))
	{
		if (Face && Step.Verb == TEXT("settle"))
		{
			// (natively a garment is no fetch: it is read, fitted and shown some frames later)
			constexpr double GarmentsSeconds = 20.0;
			if (Face->IsOutfitPending() && Now - Step.Start < GarmentsSeconds)
			{
				return;
			}
			Face->LogOnScreen(/*bAlways*/ true);
		}
		ScriptStep.Reset();
	}
}
