#pragma once

#include "CoreMinimal.h"
#include "GPUSkinPublicDefs.h"
#include "MwhOutfitFit.h"

struct FClothSimulData;
struct FMeshToMeshVertData;

/**
 * The strings of a garment (the legacy Hoodie's drawstrings: MwhOutfitFit::FHungPiece) as two short ropes of their own (mwh.Cloth.Strings).
 *
 * They were a part of the garment's cloth: a ribbon of six pairs of particles each, held off the BODY by its backstop, drawn from the cloth. So they lay under the garment's
 * cloth wherever that is drawn elsewhere than where the ribbon was fitted (a pose correction, a swing), bent only at the six levels, like wire, and with the arms up, where the
 * garment is drawn as it is skinned, there was nothing left that hung.
 *
 * Here each is a chain of points a centimetre apart that hangs from its eyelet as the garment is DRAWN, falls, swings, and lies on the cloth of the chest as that is drawn (a map
 * of heights, made each frame from a few hundred of the garment's vertices). The two do not pass through each other. How it reaches the screen: the string's vertices are
 * mapped to particles that the solver does not know, put behind its own when the renderer asks for them (UMwhGarmentComponent::GetUpdateClothSimulationData_AnyThread). The
 * renderer draws share x cloth + (1 - share) x skinned with one share for the whole garment, 0 with the arms up; a string's vertices all skin with one set of weights, so what the
 * second part gives is known here, and the particles are placed so that the sum is the string (the share is kept at LeastShare or over for that).
 */
namespace MwhGarmentStrings
{
	/** The least share of the cloth a garment with strings is drawn with: the garment moves by this much of its cloth's way with the arms up, a string's particles by its inverse */
	constexpr float LeastShare = 1.f / 64.f;

	/** What a fit makes of a garment's strings; nothing in it changes afterwards */
	struct FDef
	{
		struct FStringDef
		{
			/** Its first particle among the strings' (Rest): Levels pairs (left, right) down the string, then the two pairs of the straight one that the lower LODs are drawn from */
			int32 First = 0;
			int32 Levels = 0;
			float Length = 0.f, Radius = 0.f;
			/** The cloth at its eyelet (three of Vertices, and where between them), and its first point from there */
			int32 Eyelet[3] = { 0, 0, 0 };
			FVector3f EyeletBary = FVector3f::ZeroVector, FromEyelet = FVector3f::ZeroVector;
			/** One of its own vertices (LOD 0): they all have the same weights */
			int32 Vertex = 0;
		};
		TArray<FStringDef> Strings;
		/** The clothing asset (its index in the mesh) and how many particles its solver has: the strings' come after them */
		int32 MeshAsset = INDEX_NONE;
		int32 NumParticles = 0;
		/** The strings' particles as fitted, and the normals their mapping was made with */
		TArray<FVector3f> Rest, RestNormals;
		/** The chest: axes at rest (across, down, out), the place they start from, and a grid over it (Rows x Columns, a Vertices index or INDEX_NONE) */
		FVector3f Origin = FVector3f::ZeroVector, Side = FVector3f::XAxisVector, Down = -FVector3f::ZAxisVector, Out = FVector3f::YAxisVector;
		int32 Columns = 0, Rows = 0;
		TArray<int32> Grid;
		/** Where the grid ends (cm along Side and Down from Origin) */
		FVector2f Low = FVector2f::ZeroVector, High = FVector2f::ZeroVector;
		/** LOD 0's vertices the chest is read from, where they were fitted, and how each is drawn from the cloth: its triangles (Rides from First[V] to First[V + 1]) and its share */
		struct FRide
		{
			uint16 Particle[3] = { 0, 0, 0 };
			FVector3f Bary = FVector3f::ZeroVector;
			float Off = 0.f, Weight = 0.f;
		};
		TArray<int32> Vertices;
		TArray<FVector3f> Shape;
		TArray<int32> First;
		TArray<FRide> Rides;
		TArray<float> Share;
	};

	/**
	 * The fit's thread, once the garment's own cloth mapping is made (InOutMapped, InOutMapping: per LOD the vertices drawn from the cloth and how): the strings, and their
	 * vertices' entries added to the mapping. ByPiece: per LOD and piece its vertices; Before: the shape before the pieces were hung. Null: none of the pieces has room for a rope.
	 */
	TSharedPtr<const FDef, ESPMode::ThreadSafe> Make(const MwhOutfitFit::FTopology& Topology, TConstArrayView<MwhOutfitFit::FHungPiece> Pieces, const TArray<TArray<TArray<int32>>>& ByPiece,
		const TArray<TArray<FVector3f>>& Before, const TArray<TArray<FVector3f>>& Positions, const TArray<TArray<uint8>>& Tangents, TConstArrayView<uint8> HighPrecision, int32 MeshAsset,
		int32 NumParticles, TArray<TArray<int32>>& InOutMapped, TArray<TArray<FMeshToMeshVertData>>& InOutMapping);

	/** Takes the strings' vertices (per LOD) out of a garment's pose corrections: they are drawn where the rope is */
	void LeaveOut(const TArray<TArray<int32>>& Vertices, MwhOutfitFit::FPoseCorrectives& InOut);

	/** What a string is made to do, read once a frame */
	struct FSettings
	{
		/** Its middle line keeps this and its own thickness over the cloth (cm) */
		float GapCm = 0.12f;
		/** What the air takes of its speed (per second), and what the cloth it lies on takes (of the speed along it, per step of 1/120 s) */
		float Air = 1.5f, Friction = 0.12f;
		/** How much of the chest's own motion it feels; the rest carries it along. (All of it: in the Run the chest falls faster than a string does, and both flew up to the chin at
		 *  every step) */
		float Inertia = 0.35f;
		/** How far it bends at a point at most (degrees): a cord, not a thread */
		float BendDeg = 22.f;
		/** The least they stay apart from side to side, as a share of their eyelets' distance (0: they only do not go through each other) */
		float Apart = 0.6f;
	};

	/** What came of a frame, for a line */
	struct FStats
	{
		float Ms = 0.f, LeastGapCm = 0.f, MostBendDeg = 0.f, MostOutCm = 0.f;
		int32 Restarts = 0;
	};

	/** The ropes in motion: one garment's. Any thread, one at a time */
	class FRopes
	{
	public:
		/** Game thread: the garment put on or fitted anew (null: it has no strings). Weights: LOD 0's, as the GPU has them */
		void Set(TSharedPtr<const FDef, ESPMode::ThreadSafe> InDef, TConstArrayView<FSkelMeshSkinWeightInfo> Weights);
		/** Game thread: LOD 0's vertices as they are skinned now, the pose corrections in (all of the garment's; empty: as fitted) */
		void SetShape(TConstArrayView<FVector3f> Lod0);
		const FDef* Get() const { return Def.Get(); }
		/** The bones (of the garment's mesh) whose matrices Draw wants, in its order */
		TConstArrayView<int32> GetBones() const { return Bones; }
		/** One frame: moves the ropes on by Seconds (once per Frame), puts their particles behind the solver's and answers the share to draw the cloth with */
		float Draw(uint64 Frame, float Seconds, TConstArrayView<FMatrix44f> Matrices, const FMatrix& ToWorld, float Share, const FSettings& Settings, FClothSimulData& InOut);
		FStats GetStats() const { return Stats; }

	private:
		struct FSkin
		{
			uint8 Bone[MAX_TOTAL_INFLUENCES] = {};
			float Weight[MAX_TOTAL_INFLUENCES] = {};
			int32 Num = 0;
		};
		/** The chest's axes in the world */
		struct FAxes
		{
			FVector3f At = FVector3f::ZeroVector, Side = FVector3f::XAxisVector, Down = -FVector3f::ZAxisVector, Out = FVector3f::YAxisVector;
			FVector3f To(const FVector3f& World) const { const FVector3f D = World - At; return FVector3f(D | Side, D | Down, D | Out); }
			FVector3f From(const FVector3f& Local) const { return At + Side * Local.X + Down * Local.Y + Out * Local.Z; }
		};
		struct FRope
		{
			TArray<FVector3f> Now, Before;
			FVector3f Eyelet = FVector3f::ZeroVector;
		};
		FMatrix44f MatrixOf(const FSkin& Skin, TConstArrayView<FMatrix44f> Matrices) const;
		void ReadChest(TConstArrayView<FVector3f> Points, TConstArrayView<FVector3f> Eyelets, const FAxes& Axes);
		bool HeightAt(float X, float Y, float& OutHeight, FVector2f& OutSlope) const;
		void Step(const FAxes& Last, const FAxes& Axes, TConstArrayView<FVector3f> Eyelets, float Seconds, const FSettings& Settings);
		static FAxes Between(const FAxes& A, const FAxes& B, float Alpha);

		TSharedPtr<const FDef, ESPMode::ThreadSafe> Def;
		TArray<int32> Bones;
		/** Per vertex of the chest, then per string */
		TArray<FSkin> Skins;
		TArray<FVector3f> Shape;
		TArray<FRope> Ropes;
		FAxes Chest;
		uint64 LastFrame = 0;
		/** How long the last step was (s): the way a point keeps from it is a distance, not a speed */
		float LastStep = 1.f / 120.f;
		bool bRunning = false;
		/** Heights of the drawn cloth over the chest's axes, a cell every CellCm */
		static constexpr float CellCm = 0.7f;
		int32 CellsWide = 0, CellsLong = 0;
		TArray<float> Heights;
		/** The frame's particles in the component's space (places, normals) */
		TArray<FVector3f> DrawnPlaces, DrawnNormals;
		FStats Stats;
		mutable FCriticalSection Lock;
	};
}
