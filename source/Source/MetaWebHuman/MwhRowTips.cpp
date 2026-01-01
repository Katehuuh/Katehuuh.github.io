#include "MwhRowTips.h"

#include "MwhPage.h"
#include "SMwhCreatorPanel.h"

namespace MwhRowTips
{
	namespace
	{
		// (what each control does was looked up, not guessed from its name: the material parameter it sets, MwhFaceAppearance.cpp and MwhLiveWardrobe.cpp, or
		// the model's own code; a text gives no direction where neither shows one)
		const FMwhRowTip Table[] = {
			// ---- Blend, Head Transform and Head Sculpt
			{ TEXT("Head"), TEXT("Manipulator Size"), TEXT("How large the handles on the character are. 1 is their normal size.") },
			{ TEXT("Head"), TEXT("Size"), TEXT("How large the handles on the face are. 1 is their normal size.") },
			{ TEXT("Head"), TEXT("Speed"), TEXT("How far the face moves for each move of the mouse. Lower it for fine work.") },
			{ TEXT("Head"), TEXT("Symmetric Manipulation"), TEXT("What you do on one side of the face happens on the other side too. The S key turns it on and off.") },
			{ TEXT("Head"), TEXT("Hide While Dragging"), TEXT("Hides the other handles while you drag one.") },
			{ TEXT("Head"), TEXT("Show Manipulators"), TEXT("Shows the handles on the character.") },
			{ TEXT("Head"), TEXT("Blend Space"), TEXT("What a handle on the head takes from the presets: the proportions, the features, or both.") },
			{ TEXT("Head"), TEXT("Blend Type"), TEXT("What a handle on the body takes from the presets: the skeleton, the shape, or both.") },
			{ TEXT("Head"), TEXT("Delta"), TEXT("How much of this head's own fine shape lies on top of the smooth head model. At 0 only the model is left.") },
			{ TEXT("Head"), TEXT("Global Delta"), TEXT("How much of this head's own fine shape lies on top of the smooth head model. At 0 only the model is left.") },
			{ TEXT("Head"), TEXT("Head Scale"), TEXT("Higher makes the whole head larger on its body. 1 is its own size.") },

			// ---- Teeth & Eyelashes (Head & Body)
			{ TEXT("Teeth"), TEXT("Editable Property"), TEXT("The shapes of the handles in the picture, one at a time. Pick one, then set its number.") },
			{ TEXT("Teeth"), TEXT("Variation"), TEXT("Goes through eight other sets of teeth, one after the other. At 0 the teeth are the standard ones.") },
			{ TEXT("Teeth"), TEXT("Jaw Open"), TEXT("How far the mouth stands open while the teeth are shown.") },
			{ TEXT("Teeth"), TEXT("Enable Grooms"), TEXT("Draws the eyelashes hair by hair. Off: the simple lashes of the face only.") },

			// ---- Body Params
			{ TEXT("Body"), TEXT("Show Measurements"), TEXT("Draws a line on the body for every pinned measurement.") },
			{ TEXT("Body"), TEXT("Scale Ranges by Height"), TEXT("The sliders' ranges follow the height, so that the body keeps believable proportions.") },
			{ TEXT("Body"), TEXT("Unlock Body Ranges"), TEXT("The measurements' sliders go further than usual, by the multiplier below.") },
			{ TEXT("Body"), TEXT("Parameters Range Multiplier"), TEXT("How much further the measurements' sliders go. Only the sliders change, not the body.") },
			{ TEXT("Body"), TEXT("Body Delta"), TEXT("How much of this body's own fine shape lies on top of the smooth body model. At 0 only the model is left.") },

			// ---- the body's measurements (FindMeasurement: the labels are the Creator's, SMetaHumanCharacterEditorParametricView.cpp GetLabelForConstraintName)
			{ TEXT("Measurements"), TEXT("Masculine/Feminine"), TEXT("Moves the whole body between a masculine and a feminine build.") },
			{ TEXT("Measurements"), TEXT("Muscularity"), TEXT("Higher puts more muscle on the whole body.") },
			{ TEXT("Measurements"), TEXT("Fat"), TEXT("Higher puts more fat on the whole body.") },
			{ TEXT("Measurements"), TEXT("Height"), TEXT("How tall the body is, in cm.") },
			{ TEXT("Measurements"), TEXT("Across Shoulder"), TEXT("How wide the shoulders are, in cm. Together with Front Interscye Length it shapes the shoulders.") },
			{ TEXT("Measurements"), TEXT("Shoulder to Apex"), TEXT("From the shoulder down to the tip of the chest, in cm. Higher sets the chest lower.") },
			{ TEXT("Measurements"), TEXT("Front Interscye Length"), TEXT("Across the front from armpit to armpit, in cm. Together with Across Shoulder it shapes the chest.") },
			{ TEXT("Measurements"), TEXT("Chest"), TEXT("The girth of the chest at its fullest, in cm. The larger it is against Underbust, the further the chest stands out.") },
			{ TEXT("Measurements"), TEXT("Bust Span"), TEXT("How far apart the tips of the chest are, in cm.") },
			{ TEXT("Measurements"), TEXT("Underbust"), TEXT("The girth right under the chest, in cm. Higher at the same Chest lets the chest stand out less.") },
			{ TEXT("Measurements"), TEXT("Neck to Waist"), TEXT("How long the upper body is, from the neck to the waist, in cm.") },
			{ TEXT("Measurements"), TEXT("Waist"), TEXT("The girth of the waist, in cm.") },
			{ TEXT("Measurements"), TEXT("High Hip"), TEXT("The girth between the waist and the hips, in cm. Together with Hip it shapes the curve below the waist.") },
			{ TEXT("Measurements"), TEXT("Hip"), TEXT("The girth of the hips at their fullest, in cm.") },
			{ TEXT("Measurements"), TEXT("Neck"), TEXT("The girth of the neck, in cm.") },
			{ TEXT("Measurements"), TEXT("Neck Base"), TEXT("The girth of the neck where it meets the shoulders, in cm.") },
			{ TEXT("Measurements"), TEXT("Neck Length"), TEXT("How long the neck is, in cm.") },
			{ TEXT("Measurements"), TEXT("Upper Arm Length"), TEXT("From the shoulder to the elbow, in cm.") },
			{ TEXT("Measurements"), TEXT("Lower Arm Length"), TEXT("From the elbow to the wrist, in cm.") },
			{ TEXT("Measurements"), TEXT("Forearm"), TEXT("The girth of the forearm, in cm.") },
			{ TEXT("Measurements"), TEXT("Bicep"), TEXT("The girth of the upper arm, in cm.") },
			{ TEXT("Measurements"), TEXT("Elbow"), TEXT("The girth of the elbow, in cm.") },
			{ TEXT("Measurements"), TEXT("Wrist"), TEXT("The girth of the wrist, in cm.") },
			{ TEXT("Measurements"), TEXT("Hand Circumference"), TEXT("The girth of the hand, in cm.") },
			{ TEXT("Measurements"), TEXT("Inseam"), TEXT("From the crotch to the floor, in cm. Higher at the same Height gives longer legs and a shorter upper body.") },
			{ TEXT("Measurements"), TEXT("Thigh"), TEXT("The girth of the thigh, in cm.") },
			{ TEXT("Measurements"), TEXT("Knee"), TEXT("The girth of the knee, in cm.") },
			{ TEXT("Measurements"), TEXT("Calf"), TEXT("The girth of the calf, in cm.") },
			{ TEXT("Measurements"), TEXT("Shoulder Height"), TEXT("How high the shoulders are above the floor, in cm. It follows from the other measurements and cannot be set.") },
			{ TEXT("Measurements"), TEXT("Rise"), TEXT("From the front of the waist between the legs to the back of it, in cm. It follows from the other measurements and cannot be set.") },

			// ---- Skin
			{ TEXT("Skin"), TEXT("Skin Tone"), TEXT("The color of the skin, on the face and the body.") },
			{ TEXT("Skin"), TEXT("Body Texture Index"), TEXT("Picks the skin of the body from nine textures.") },
			{ TEXT("Skin"), TEXT("Use Texture Index Filters"), TEXT("Finds a face texture by what the face is like. Off: by its number.") },
			{ TEXT("Skin"), TEXT("Texture Filter"), TEXT("Leaves only the face textures of this kind in the list. --- leaves them all.") },
			{ TEXT("Skin"), TEXT("Face Filter Index"), TEXT("Goes through the face textures that the filters leave.") },
			{ TEXT("Skin"), TEXT("Face Texture Index"), TEXT("Picks the skin of the face by its number. While the filters are on, Face Filter Index does it.") },
			{ TEXT("Skin"), TEXT("Texture Position Offset"), TEXT("How much of the face texture's own fine relief goes into the shape of the face. At 0 the face is smoother.") },
			{ TEXT("Skin"), TEXT("Roughness"), TEXT("Higher makes the skin more matt, lower more shiny.") },
			{ TEXT("Skin"), TEXT("Underwear"), TEXT("Underwear printed on the skin, so any outfit fits over it. A style picked here takes the place of the Sports Set.") },
			{ TEXT("Skin"), TEXT("Show Top Underwear"), TEXT("Shows the top of the underwear printed on the skin. Briefs and Thong have none.") },
			{ TEXT("Skin"), TEXT("Show Hands"), TEXT("Opens the hands and turns the camera to them, to judge their skin and nails. The character must be rigged first.") },
			{ TEXT("Skin"), TEXT("Palm Lightness"), TEXT("Higher makes the palms lighter.") },
			{ TEXT("Skin"), TEXT("Palm Tint"), TEXT("Shifts the color of the palms.") },
			{ TEXT("Skin"), TEXT("Palm Cavity Darkness"), TEXT("Higher makes the lines and folds of the palms darker.") },
			{ TEXT("Skin"), TEXT("Fingernail Tint Color"), TEXT("The color painted on the fingernails. It shows once Fingernail Tint Intensity is above 0.") },
			{ TEXT("Skin"), TEXT("Fingernail Tint Intensity"), TEXT("How much of the tint color covers the fingernails. At 0 they are bare.") },
			{ TEXT("Skin"), TEXT("Fingernail Metallic"), TEXT("Higher makes the fingernails shine like metal.") },
			{ TEXT("Skin"), TEXT("Fingernail Roughness"), TEXT("Higher makes the fingernails more matt, lower more glossy.") },
			{ TEXT("Skin"), TEXT("Toenail Tint Color"), TEXT("The color painted on the toenails. It shows once Toenail Tint Intensity is above 0.") },
			{ TEXT("Skin"), TEXT("Toenail Tint Intensity"), TEXT("How much of the tint color covers the toenails. At 0 they are bare.") },
			{ TEXT("Skin"), TEXT("Toenail Metallic"), TEXT("Higher makes the toenails shine like metal.") },
			{ TEXT("Skin"), TEXT("Toenail Roughness"), TEXT("Higher makes the toenails more matt, lower more glossy.") },
			{ TEXT("Skin"), TEXT("Density"), TEXT("How many freckles there are. The part of the face they cover stays the same.") },
			{ TEXT("Skin"), TEXT("Strength"), TEXT("How strongly the freckles show. At 0 there are none to see.") },
			{ TEXT("Freckles"), TEXT("Saturation"), TEXT("Higher gives the freckles a stronger color, lower a greyer one.") },
			{ TEXT("Skin"), TEXT("Tone Shift"), TEXT("Shifts the color of the freckles.") },
			{ TEXT("Skin"), TEXT("Redness"), TEXT("Higher makes the area picked in the picture redder. 0.5 leaves it as it is.") },
			{ TEXT("Accents"), TEXT("Saturation"), TEXT("Higher gives the area picked in the picture a stronger color. 0.5 leaves it as it is.") },
			{ TEXT("Skin"), TEXT("Lightness"), TEXT("Higher makes the area picked in the picture lighter. 0.5 leaves it as it is.") },

			// ---- Eyes
			{ TEXT("Iris"), TEXT("Rotation"), TEXT("Turns the pattern of the iris around the pupil.") },
			{ TEXT("Eyes"), TEXT("Primary Color"), TEXT("The first of the iris's two colors.") },
			{ TEXT("Eyes"), TEXT("Secondary Color"), TEXT("The second of the iris's two colors. Color Blend and Blend Method say where it shows.") },
			{ TEXT("Eyes"), TEXT("Color Blend"), TEXT("Shares the iris out between its primary and its secondary color.") },
			{ TEXT("Eyes"), TEXT("Blend Method"), TEXT("Radial: one color lies as a ring around the pupil. Structural: the two mix along the pattern of the iris.") },
			{ TEXT("Eyes"), TEXT("Shadow Details"), TEXT("Higher makes the shadows in the pattern of the iris stronger.") },
			{ TEXT("Eyes"), TEXT("Limbal Ring Size"), TEXT("The size of the dark ring at the edge of the iris.") },
			{ TEXT("Eyes"), TEXT("Limbal Ring Softness"), TEXT("Higher makes the ring at the edge of the iris softer.") },
			{ TEXT("Eyes"), TEXT("Limbal Ring Color"), TEXT("The color of the ring at the edge of the iris. The darker it is, the stronger the ring.") },
			{ TEXT("Eyes"), TEXT("Global Saturation"), TEXT("Higher makes the colors of the iris stronger. At 0 the iris is grey.") },
			{ TEXT("Eyes"), TEXT("Global Tint"), TEXT("A color laid over the whole iris. White changes nothing.") },
			{ TEXT("Eyes"), TEXT("Dilation"), TEXT("Higher opens the pupil wider.") },
			{ TEXT("Eyes"), TEXT("Feather"), TEXT("Higher makes the edge of the pupil softer.") },
			{ TEXT("Eyes"), TEXT("Size"), TEXT("Higher makes the cornea larger, and the iris with it.") },
			{ TEXT("Eyes"), TEXT("Limbus Softness"), TEXT("Higher lets the cornea pass more softly into the white of the eye.") },
			{ TEXT("Eyes"), TEXT("Limbus Color"), TEXT("The color where the cornea meets the white of the eye. White changes nothing.") },
			{ TEXT("Sclera"), TEXT("Rotation"), TEXT("Turns the white of the eye, and its veins with it.") },
			{ TEXT("Eyes"), TEXT("Use Custom Tint"), TEXT("On: the white of the eye takes the color below. Off: its color follows the skin tone.") },
			{ TEXT("Eyes"), TEXT("Tint"), TEXT("The color of the white of the eye. It can be set while Use Custom Tint is on.") },
			{ TEXT("Eyes"), TEXT("Transmission Spread"), TEXT("How far the transmission color spreads in the white of the eye.") },
			{ TEXT("Eyes"), TEXT("Transmission Color"), TEXT("The color of the light that shines through the white of the eye. White changes nothing.") },
			{ TEXT("Eyes"), TEXT("Vascularity Intensity"), TEXT("Higher makes the veins in the white of the eye stronger.") },
			{ TEXT("Eyes"), TEXT("Vascularity Coverage"), TEXT("Higher spreads the veins over more of the white of the eye.") },

			// ---- Makeup
			{ TEXT("Makeup"), TEXT("Apply Foundation"), TEXT("Puts foundation on the face, with the settings below.") },
			{ TEXT("Makeup"), TEXT("Color"), TEXT("The color of the foundation. Its palette goes with the skin tone.") },
			{ TEXT("Foundation"), TEXT("Intensity"), TEXT("How much the foundation covers the skin.") },
			{ TEXT("Foundation"), TEXT("Roughness"), TEXT("Higher makes the foundation more matt, lower more shiny.") },
			{ TEXT("Makeup"), TEXT("Concealer"), TEXT("How much concealer there is, a lighter tone of the foundation.") },
			{ TEXT("Makeup"), TEXT("Primary Color"), TEXT("The main color of the eye makeup.") },
			{ TEXT("Makeup"), TEXT("Secondary Color"), TEXT("The second color of the eye makeup.") },
			{ TEXT("Eye Makeup"), TEXT("Roughness"), TEXT("Higher makes the eye makeup more matt, lower more shiny.") },
			{ TEXT("Eye Makeup"), TEXT("Opacity"), TEXT("How strongly the eye makeup covers the skin. At 0 there is none to see.") },
			{ TEXT("Eye Makeup"), TEXT("Metalness"), TEXT("Higher makes the eye makeup shine like metal.") },
			{ TEXT("Blush"), TEXT("Color"), TEXT("The color of the blush.") },
			{ TEXT("Blush"), TEXT("Intensity"), TEXT("How strongly the blush shows. At 0 there is none to see.") },
			{ TEXT("Blush"), TEXT("Roughness"), TEXT("Higher makes the blush more matt, lower more shiny.") },
			{ TEXT("Lips"), TEXT("Color"), TEXT("The color of the lipstick.") },
			{ TEXT("Lips"), TEXT("Roughness"), TEXT("Higher makes the lips more matt, lower more glossy.") },
			{ TEXT("Lips"), TEXT("Opacity"), TEXT("How strongly the lipstick covers the lips. At 0 there is none to see.") },
			{ TEXT("Lips"), TEXT("Metalness"), TEXT("Higher makes the lipstick shine like metal.") },

			// ---- Texture & Material Overrides (its maps' texts are in MwhSkinMaps.cpp)
			{ TEXT("Overrides"), TEXT("Enable Texture Overrides"), TEXT("Uses the pictures below in place of the character's own skin maps. Off keeps them for later.") },
			{ TEXT("Overrides"), TEXT("Enable Material Overrides"), TEXT("Not on a web page: a material of your own has to be compiled in the Unreal Editor.") },
			{ TEXT("Overrides"), TEXT("Inherit UI Parameters and Source Textures"), TEXT("Not on a web page: it goes with a material of your own, which the Unreal Editor has to compile.") },
			{ TEXT("Overrides"), TEXT("Show Teeth"), TEXT("Opens the mouth to show the teeth while this tool is open.") },

			// ---- Teeth & Eyelashes (Materials)
			{ TEXT("Teeth Material"), TEXT("Teeth Color"), TEXT("A color laid over the teeth. White leaves them as they are.") },
			{ TEXT("Teeth Material"), TEXT("Gum Color"), TEXT("A color laid over the gums. White leaves them as they are.") },
			{ TEXT("Teeth Material"), TEXT("Plaque Color"), TEXT("A color laid over the plaque. It shows once Plaque Amount is above 0.") },
			{ TEXT("Teeth Material"), TEXT("Plaque Amount"), TEXT("Higher shows more plaque on the teeth.") },
			{ TEXT("Teeth Material"), TEXT("Jaw Open"), TEXT("How far the mouth stands open while the teeth are shown.") },
			{ TEXT("Teeth Material"), TEXT("Dye Color"), TEXT("A dye over the eyelashes' own color. White is no dye.") },
			{ TEXT("Teeth Material"), TEXT("Color"), TEXT("The eyelashes' own color. More melanin is darker, more redness is redder.") },
			{ TEXT("Eyelashes"), TEXT("Roughness"), TEXT("Higher makes the eyelashes more matt, lower more shiny.") },

			// ---- Details: the hair, the eyebrows, the beard (one table for all of them, so the texts say "the hair")
			{ TEXT("Details"), TEXT("Hair Color"), TEXT("The hair's own color. More melanin is darker, more redness is redder.") },
			{ TEXT("Details"), TEXT("Roughness"), TEXT("Higher makes the hair more matt, lower more shiny.") },
			{ TEXT("Details"), TEXT("Whiteness"), TEXT("Higher turns more of the hair white.") },
			{ TEXT("Details"), TEXT("Lightness"), TEXT("Higher makes the hair lighter.") },
			{ TEXT("Details"), TEXT("Dye Color"), TEXT("A dye over the hair's own color. White is no dye.") },
			{ TEXT("Details"), TEXT("Use Regions"), TEXT("Gives one part of the hairstyle a color of its own.") },
			{ TEXT("Details"), TEXT("Regions"), TEXT("The color of that part of the hairstyle. More melanin is darker, more redness is redder.") },
			{ TEXT("Details"), TEXT("Regions Color"), TEXT("A dye over the color of that part of the hairstyle. White is no dye.") },
			{ TEXT("Details"), TEXT("Use Ombre"), TEXT("Lets the hair change to a second color along its length.") },
			{ TEXT("Details"), TEXT("Ombre"), TEXT("The color the hair changes to. More melanin is darker, more redness is redder.") },
			{ TEXT("Details"), TEXT("Ombre Color"), TEXT("A dye over the color the hair changes to. White is no dye.") },
			{ TEXT("Details"), TEXT("Ombre Shift"), TEXT("Moves the place along the hair where the color changes.") },
			{ TEXT("Details"), TEXT("Ombre Contrast"), TEXT("Higher makes the change of color sharper.") },
			{ TEXT("Details"), TEXT("Ombre Intensity"), TEXT("How strongly the second color shows. At 0 it does not.") },
			{ TEXT("Details"), TEXT("Use Highlights"), TEXT("Colors single strands of the hair.") },
			{ TEXT("Details"), TEXT("Highlights"), TEXT("The color of the highlighted strands. More melanin is darker, more redness is redder.") },
			{ TEXT("Details"), TEXT("Highlights Color"), TEXT("A dye over the highlighted strands. White is no dye.") },
			{ TEXT("Details"), TEXT("Highlights Variation"), TEXT("Which strands are highlighted.") },
			{ TEXT("Details"), TEXT("Highlights Blending"), TEXT("Higher blends the highlights more softly into the hair.") },
			{ TEXT("Details"), TEXT("Highlights Intensity"), TEXT("How strongly the highlights show. At 0 they do not.") },
			// ---- Details: the garments (a preset's whole outfit has them once for each garment, "Top Color 1": Of takes the garment's name off)
			{ TEXT("Details"), TEXT("Color 1"), TEXT("The main color of the garment.") },
			{ TEXT("Details"), TEXT("Color 2"), TEXT("The color of the garment's second part, such as other sleeves or a pattern.") },
			{ TEXT("Details"), TEXT("Color B"), TEXT("The color of the parts made of another fabric.") },
			{ TEXT("Details"), TEXT("Color C"), TEXT("The color of the small parts, mostly the metal ones.") },
			{ TEXT("Details"), TEXT("Primary Color Shirt"), TEXT("The main color of the shirt.") },
			{ TEXT("Details"), TEXT("Secondary Color Shirt"), TEXT("The second color of the shirt.") },
			{ TEXT("Details"), TEXT("Primary Color Short"), TEXT("The main color of the shorts.") },
			{ TEXT("Details"), TEXT("Secondary Color Short"), TEXT("The second color of the shorts.") },

			// ---- Export
			{ TEXT("DNA Export"), TEXT("DNA Head"), TEXT("Puts the head's DNA file into the download.") },
			{ TEXT("DNA Export"), TEXT("DNA Body"), TEXT("Puts the body's DNA file into the download.") },
			{ TEXT("Geometry Export"), TEXT("Head Skeletal Mesh"), TEXT("Puts the head's meshes into the file, on the skeleton.") },
			{ TEXT("Geometry Export"), TEXT("Body Skeletal Mesh"), TEXT("Puts the body's mesh into the file, on the skeleton.") },
			{ TEXT("Geometry Export"), TEXT("Full Body Skeletal Mesh"), TEXT("Makes a file with the head and the body joined as one mesh, on one skeleton.") },
		};

		/** The table's name for a tool's rows; null for a tool that has none in it */
		const TCHAR* WhereOf(EMwhPanel Tool)
		{
			switch (Tool)
			{
			case EMwhPanel::Blend:
			case EMwhPanel::BodyBlend:
			case EMwhPanel::Sculpt:
			case EMwhPanel::HeadSculpt:
				return TEXT("Head");
			case EMwhPanel::TeethEyelashes:
				return TEXT("Teeth");
			case EMwhPanel::Body:
				return TEXT("Body");
			case EMwhPanel::Skin:
			case EMwhPanel::BodySkin:
				return TEXT("Skin");
			case EMwhPanel::Eyes:
				return TEXT("Eyes");
			case EMwhPanel::Makeup:
				return TEXT("Makeup");
			case EMwhPanel::MaterialsTeethEyelashes:
				return TEXT("Teeth Material");
			case EMwhPanel::MaterialsOverrides:
				return TEXT("Overrides");
			case EMwhPanel::Costume:
				return TEXT("Details");
			case EMwhPanel::ExportDna:
				return TEXT("DNA Export");
			case EMwhPanel::ExportGeometry:
				return TEXT("Geometry Export");
			default:
				return nullptr;
			}
		}
	}

	const FMwhRowTip* Find(const TCHAR* Where, const FString& Label)
	{
		for (const FMwhRowTip& Row : Table)
		{
			if (FCString::Stricmp(Row.Where, Where) == 0 && Label.Equals(Row.Label, ESearchCase::IgnoreCase))
			{
				return &Row;
			}
		}
		return nullptr;
	}

	const FMwhRowTip* FindMeasurement(FName Name)
	{
		return Find(TEXT("Measurements"), Name.ToString());
	}

	FText Of(EMwhPanel Tool, const FString& Label, const FString& Section)
	{
		const FMwhRowTip* Row = Section.IsEmpty() ? nullptr : Find(*Section, Label);
		const TCHAR* Where = WhereOf(Tool);
		if (!Row && Where)
		{
			Row = Find(Where, Label);
			if (!Row && Tool == EMwhPanel::Costume)
			{
				for (const TCHAR* Garment : { TEXT("Top "), TEXT("Bottom "), TEXT("Shoes ") })
				{
					if (!Row && Label.StartsWith(Garment))
					{
						Row = Find(Where, Label.RightChop(FCString::Strlen(Garment)));
					}
				}
			}
		}
#if !UE_BUILD_SHIPPING
		if (!Row)
		{
			// (once a row, for the test runs that open every tool)
			static TSet<FString> Told;
			const FString Key = FString::Printf(TEXT("tool=%d section=%s label=%s"), int32(Tool), *Section.Replace(TEXT(" "), TEXT("_")), *Label.Replace(TEXT(" "), TEXT("_")));
			bool bBefore = false;
			Told.Add(Key, &bBefore);
			if (!bBefore)
			{
				MwhPage::Line(TEXT("UE_RUN MWH_ROW_TIP missing ") + Key);
			}
		}
#endif
		return Row ? FText::FromString(Row->Tip) : FText::GetEmpty();
	}
}
