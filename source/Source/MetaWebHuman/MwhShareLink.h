#pragma once

#include "CoreMinimal.h"
#include "MwhCharacterFile.h"

/**
 * A character as a short link (Docs/CYCLE4.md, Extras): the address's fragment holds what differs from a preset of this port, so nothing is
 * uploaded and nothing is stored anywhere; whoever opens the link has the preset in the app already, and gets the character back.
 *
 *   link     <page address>#c=<code>
 *   code     base64url (no padding) of: varint the payload's size, then the payload as raw deflate
 *   payload  u8 format (3; 1 and 2 are read too); the preset's name (empty: the character the app starts with); a 16-bit checksum of the base's face state and
 *            of its body state (a link made against other data is refused, never read as another face); the face state; the body state;
 *            the rest as text; a 16-bit checksum of all of it
 *   a state  its length; the 32-bit words it shares with the base's that differ (runs of them: the gap from the last run, the run's
 *            length) and their XOR with the base's, in byte planes (the high bytes of floats that moved a little are zeros, which deflate
 *            packs); then its bytes past the base's length as they are. Lossless: the shape comes back vertex for vertex. The face
 *            state's model vertices are left out (titan derives them; MetaHumanCreatorAPI::State::Deserialize reads them and drops them):
 *            the decoded state carries the base's, so the opener has the face model write the state again before it is imported.
 *   the base the preset's states as this build writes them once applied (its stored bytes may be of an older layout), its look, wardrobe
 *            and light; a preset without a body of its own has the body the app starts with (the caller makes the base). Its clothes are the
 *            garments a character wears of them (since format 3; before, its data's one outfit)
 *   the rest the name, the light rotation, the look and the wardrobe as pretty JSON, one value a line, as a line diff against the preset's:
 *            runs of kept, removed and added lines; an added line that only changes the value of the removed one carries the value alone.
 *            Numbers in added lines are quantised to 6 significant digits (a float slider's value, a colour: no visible change, though
 *            not bit for bit).
 */
namespace MwhShareLink
{
	/** The code of a character against a preset (PresetDocument: the preset as a document, PresetName: its name in the library) */
	METAWEBHUMAN_API bool Encode(const FMwhCharacterDocument& Character, const FString& PresetName, const FMwhCharacterDocument& PresetDocument, FString& OutCode,
		FString& OutError);

	/** The preset a code is made against (to fetch it before Decode; empty: the character the app starts with); false with a reason for a code
	 *  that is not one */
	METAWEBHUMAN_API bool PeekPreset(const FString& Code, FString& OutPresetName, FString& OutError);

	/** The character a code holds, against the preset it names (fetched as a document); false with a reason in plain words */
	METAWEBHUMAN_API bool Decode(const FString& Code, const FMwhCharacterDocument& PresetDocument, FMwhCharacterDocument& OutCharacter, FString& OutError);
}
