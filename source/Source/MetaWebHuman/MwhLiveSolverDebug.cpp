// The solvers' debug views of the live MetaHuman (AMwhLiveFace), off by default: what the hair, the soft tissue and the cloth meet and
// what touched this frame, drawn as lines over the picture (mwh.Debug.Hair, mwh.Debug.Tissue, mwh.Debug.Cloth), and a line of numbers
// (UE_RUN MWH_DEBUG_SOLVERS) every mwh.Debug.Every frames. Drawn once every tick of the frame has run, from what the frame's solves used and gave: the
// lines are of the same frame as the picture, so a collider that lags its body shows as one. Docs/CYCLE5.md, "Solvers".

#include "ClothCollisionData.h"
#include "ClothPhysicalMeshData.h"
#include "ClothConfigBase.h"
#include "ClothingAsset.h"
#include "ClothingSimulationInstance.h"
#include "ClothingSimulationInterface.h"
#include "ClothingSystemRuntimeTypes.h"
#include "Components/LineBatchComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "GroomComponent.h"
#include "HAL/IConsoleManager.h"
#include "MwhAnimInstance.h"
#include "MwhAnimTypes.h"
#include "MwhHairSimComponent.h"
#include "MwhHairSimulation.h"
#include "MwhLiveFace.h"
#include "MwhPage.h"
#include "MwhSculptPlayerController.h"
#include "MwhSecondaryComponent.h"
#include "MwhWardrobeTypes.h"
#include "PointWeightMap.h"
#include "Utils/ClothingMeshUtils.h"

namespace
{
	TAutoConsoleVariable<int32> CVarDebugHair(TEXT("mwh.Debug.Hair"), 0,
		TEXT("The hair solver's debug view (0: off; the sum of its parts). 1: the bodies that act on a simulated groom this frame, as the frame's solve had them, each as its outline: the "
			"physics asset's (white), the body's capsules with the palms (cyan), the trunk's skin spheres (green), the face's spheres (magenta); one a node was pushed off this frame is red; "
			"and the piece of a guide that ends at each node that was pushed, in the colour of its body's kind. 2: also the bodies no node has as its nearest (dim). 4: every guide's "
			"nodes as a line (yellow)."));
	TAutoConsoleVariable<int32> CVarDebugTissue(TEXT("mwh.Debug.Tissue"), 0,
		TEXT("The soft tissue solver's debug view (0: off). 1: each handle from its skinned place (blue cross) to where the tissue is (five times as long as it is, in a heat colour: blue "
			"near its skin, green, yellow, red at the farthest the handle may go), the handles' neighbour constraints (grey), the colliders the tissue meets (green outlines), the handles a "
			"collider pushed this frame (red crosses) and the limb points that press the skin (pink). 2: also every collider fitted to the body, whatever meets it (dim green)."));
	TAutoConsoleVariable<int32> CVarDebugCloth(TEXT("mwh.Debug.Cloth"), 0,
		TEXT("The cloth's debug view (0: off). 1: the colliders the worn garment's cloth was given this frame (yellow outlines: capsules on the body's bones; orange: the balls that go with a "
			"soft region's tissue or a finger) and its simulation mesh as simulated (white where a particle is free, blue where the garment holds it). 2: also each free particle from its "
			"skinned place to where the cloth has it (a heat colour: blue near, red at the farthest it may go) and a red cross on one inside a collider it was given."));
	TAutoConsoleVariable<int32> CVarDebugClothLayer(TEXT("mwh.Debug.ClothLayer"), -1,
		TEXT("The garment the cloth's debug view shows: 0 the top's layer, 1 the bottom's, 2 the shoes'; -1: the first garment with cloth."));
	TAutoConsoleVariable<int32> CVarDebugEvery(TEXT("mwh.Debug.Every"), 30, TEXT("The solvers' debug views write their line of numbers (UE_RUN MWH_DEBUG_SOLVERS) every this many frames."));
	TAutoConsoleVariable<int32> CVarDebugHairAbove(TEXT("mwh.Debug.HairAbove"), 0,
		TEXT("With mwh.Debug.Hair: the line of numbers also says how far the hair's bodies stand over the skin as drawn (above_cm: per kind the highest point of a body's surface "
			"over the skin, the points more than a centimetre over it, the points probed, the body and bone of the highest). 1: the bodies that are some node's nearest; 2: all. "
			"The skin is posed on the CPU for it: a test's."));
	TAutoConsoleVariable<FString> CVarDebugFollowBone(TEXT("mwh.Debug.FollowBone"), TEXT(""),
		TEXT("While a solver's debug view is on: the camera's target rides this bone of the body as the frame's ticks left it (a test's close-up of a moving body; empty: off)."));
	TAutoConsoleVariable<int32> CVarDebugDraw(TEXT("mwh.Debug.Draw"), 1, TEXT("0: the solvers' debug views write their line of numbers and draw nothing (a test's: the picture as it is without them)."));
	TAutoConsoleVariable<int32> CVarDebugOnTop(TEXT("mwh.Debug.OnTop"), 1,
		TEXT("The solvers' debug views are drawn over the picture (1), or behind what covers them (0). The lines have no motion vectors: on a fast motion the temporal anti-aliasing "
			"trails them behind the body by a frame's motion or more (r.AntiAliasingMethod 1 while a recording needs them on the frame)."));

	/** The lines of a frame. A round body is drawn as its outline from the eye: one circle a sphere, two circles and two lines a capsule */
	struct FDebugLines
	{
		TArray<FBatchedLine> Lines;
		FVector Eye = FVector::ZeroVector;
		uint8 Depth = SDPG_Foreground;

		void Line(const FVector& A, const FVector& B, const FLinearColor& Color, float Thickness = 0.f)
		{
			Lines.Emplace(A, B, Color, 0.f, Thickness, Depth);
		}
		void Cross(const FVector& At, double Size, const FLinearColor& Color)
		{
			Line(At - FVector(Size, 0, 0), At + FVector(Size, 0, 0), Color);
			Line(At - FVector(0, Size, 0), At + FVector(0, Size, 0), Color);
			Line(At - FVector(0, 0, Size), At + FVector(0, 0, Size), Color);
		}
		void Sphere(const FVector& Centre, double Radius, const FLinearColor& Color, float Thickness = 0.f)
		{
			constexpr int32 Sides = 24;
			FVector X, Y;
			(Centre - Eye).GetSafeNormal().FindBestAxisVectors(X, Y);
			FVector Last = Centre + X * Radius;
			for (int32 Side = 1; Side <= Sides; ++Side)
			{
				const double Angle = 2.0 * UE_DOUBLE_PI * double(Side) / double(Sides);
				const FVector Next = Centre + (X * FMath::Cos(Angle) + Y * FMath::Sin(Angle)) * Radius;
				Line(Last, Next, Color, Thickness);
				Last = Next;
			}
		}
		/** A capsule from A to B with a radius at each end (a sphere when the two are one point) */
		void Capsule(const FVector& A, const FVector& B, double RadiusA, double RadiusB, const FLinearColor& Color, float Thickness = 0.f)
		{
			Sphere(A, RadiusA, Color, Thickness);
			const FVector Side = FVector::CrossProduct(B - A, (A + B) * 0.5 - Eye).GetSafeNormal();
			if (!Side.IsNearlyZero())
			{
				Sphere(B, RadiusB, Color, Thickness);
				Line(A + Side * RadiusA, B + Side * RadiusB, Color, Thickness);
				Line(A - Side * RadiusA, B - Side * RadiusB, Color, Thickness);
			}
		}
		void Box(const FTransform& Place, const FVector& HalfSize, const FLinearColor& Color, float Thickness = 0.f)
		{
			FVector Corners[8];
			for (int32 Corner = 0; Corner < 8; ++Corner)
			{
				Corners[Corner] = Place.TransformPosition(FVector((Corner & 1) ? HalfSize.X : -HalfSize.X, (Corner & 2) ? HalfSize.Y : -HalfSize.Y, (Corner & 4) ? HalfSize.Z : -HalfSize.Z));
			}
			for (int32 Corner = 0; Corner < 8; ++Corner)
			{
				for (const int32 Bit : { 1, 2, 4 })
				{
					if (!(Corner & Bit))
					{
						Line(Corners[Corner], Corners[Corner | Bit], Color, Thickness);
					}
				}
			}
		}
	};

	FLinearColor Dim(const FLinearColor& Color)
	{
		return FLinearColor(Color.R * 0.3f, Color.G * 0.3f, Color.B * 0.3f, 1.f);
	}

	/** A share of a limit as a colour: blue at none of it, then green, yellow, and red at all of it */
	FLinearColor Heat(float Share)
	{
		const FLinearColor Stops[4] = { FLinearColor(0.15f, 0.35f, 1.f), FLinearColor(0.1f, 0.9f, 0.2f), FLinearColor(1.f, 0.9f, 0.1f), FLinearColor(1.f, 0.05f, 0.05f) };
		const float At = FMath::Clamp(Share, 0.f, 1.f) * 3.f;
		const int32 First = FMath::Min(int32(At), 2);
		return FMath::Lerp(Stops[First], Stops[First + 1], At - float(First));
	}

	/** A whole number of a cloth config (the engine's Chaos cloth plugin's class, read by name without linking it; -1: no such property) */
	int32 ConfigInt(const UObject* Config, const TCHAR* Property)
	{
		const FIntProperty* Int = Config ? FindFProperty<FIntProperty>(Config->GetClass(), Property) : nullptr;
		return Int ? *Int->ContainerPtrToValuePtr<int32>(Config) : -1;
	}

	/** The kinds of the hair's bodies: the physics asset's, the host's capsules, the trunk's skin spheres, the face's spheres, one the host's stand in for */
	enum EHairBody : int32 { HairBody_Asset, HairBody_Capsule, HairBody_Skin, HairBody_Face, HairBody_Replaced, HairBody_Count };
	const TCHAR* const HairBodyNames[HairBody_Count] = { TEXT("asset"), TEXT("capsule"), TEXT("skin"), TEXT("face"), TEXT("replaced") };
	const FLinearColor HairBodyColors[HairBody_Count] = { FLinearColor(0.9f, 0.9f, 0.9f), FLinearColor(0.f, 0.8f, 1.f), FLinearColor(0.1f, 0.9f, 0.2f), FLinearColor(1.f, 0.2f, 0.9f),
		FLinearColor(0.25f, 0.25f, 0.25f) };

	int32 KindOf(const FMwhHairSimDebug::FBody& Body)
	{
		return Body.bOff ? HairBody_Replaced : Body.bSkin ? HairBody_Skin : Body.bOwnRest ? HairBody_Face : Body.bHost ? HairBody_Capsule : HairBody_Asset;
	}
}

bool AMwhLiveFace::WantsSolverDebug()
{
	return CVarDebugHair.GetValueOnGameThread() > 0 || CVarDebugTissue.GetValueOnGameThread() > 0 || CVarDebugCloth.GetValueOnGameThread() > 0;
}

void AMwhLiveFace::DrawSolverDebug(UWorld* World, ELevelTick TickType, float DeltaSeconds)
{
	if (World != GetWorld())
	{
		return;
	}
	const int32 Hair = CVarDebugHair.GetValueOnGameThread(), Tissue = CVarDebugTissue.GetValueOnGameThread(), Cloth = CVarDebugCloth.GetValueOnGameThread();
	// the solvers gather what the views show only while a view is on
	for (UMwhHairSimComponent* Sim : HairSimComponents)
	{
		if (Sim)
		{
			Sim->SetDebug(Hair > 0);
		}
	}
	if (Secondary)
	{
		Secondary->SetDebug(Tissue > 0);
	}
	if (Hair <= 0 && Tissue <= 0 && Cloth <= 0)
	{
		// the views went off: what the hair's bodies did while they were on, then nothing is left of the views
		LogSolverDebugBodies();
		FWorldDelegates::OnWorldPostActorTick.Remove(SolverDebugHandle);
		SolverDebugHandle.Reset();
		if (SolverDebugLines)
		{
			SolverDebugLines->DestroyComponent();
			SolverDebugLines = nullptr;
		}
		SolverDebugBodies.Reset();
		return;
	}
	{
		// (a test's camera that rides a bone: placed once the frame's ticks have posed the body, so the picture's crop does not move with the clip)
		const FString Follow = CVarDebugFollowBone.GetValueOnGameThread();
		AMwhSculptPlayerController* Rider = Follow.IsEmpty() ? nullptr : Cast<AMwhSculptPlayerController>(World->GetFirstPlayerController());
		if (Rider && BodyComponent && BodyComponent->GetBoneIndex(FName(*Follow)) != INDEX_NONE)
		{
			Rider->FollowTarget(BodyComponent->GetBoneLocation(FName(*Follow)));
		}
	}
	if (!SolverDebugLines)
	{
		SolverDebugLines = NewObject<ULineBatchComponent>(this, TEXT("SolverDebugLines"));
		// (drawn wherever the camera looks: its bounds are not followed)
		SolverDebugLines->bCalculateAccurateBounds = false;
		SolverDebugLines->RegisterComponent();
	}
	FDebugLines Draw;
	Draw.Depth = CVarDebugOnTop.GetValueOnGameThread() != 0 ? SDPG_Foreground : SDPG_World;
	if (const APlayerController* Controller = World->GetFirstPlayerController())
	{
		FRotator Looks;
		Controller->GetPlayerViewPoint(Draw.Eye, Looks);
	}
	const FLinearColor Red(1.f, 0.05f, 0.05f);
	FString Numbers;
	// (the line of numbers, and what is measured for it alone: every mwh.Debug.Every frames)
	const bool bNumbers = (SolverDebugFrame + 1) % FMath::Max(CVarDebugEvery.GetValueOnGameThread(), 1) == 0;

	// ---- the hair: what each simulated groom's solve met this frame (the solve is waited for: the lines are this frame's)
	if (Hair > 0)
	{
		SolverDebugBodies.SetNum(HairSimComponents.Num());
		FMwhHairSimDebug Debug;
		for (int32 Slot = 0; Slot < HairSimComponents.Num() && Slot < GroomComponents.Num(); ++Slot)
		{
			UMwhHairSimComponent* Sim = HairSimComponents[Slot];
			const UGroomComponent* Groom = GroomComponents[Slot];
			if (!Sim || !Groom || !Groom->IsVisible() || !Sim->GetDebug(Debug))
			{
				continue;
			}
			const FTransform ToWorld = Groom->GetComponentTransform();
			TArray<FSolverDebugBody>& Ever = SolverDebugBodies[Slot];
			if (Ever.Num() != Debug.Bodies.Num())
			{
				Ever.Reset();
				Ever.SetNum(Debug.Bodies.Num());
			}
			int32 Nearest = 0, Touched = 0, Hits = 0;
			double MostMoved = 0.0;
			float LagByKind[HairBody_Count] = {};
			for (int32 Index = 0; Index < Debug.Bodies.Num(); ++Index)
			{
				const FMwhHairSimDebug::FBody& Body = Debug.Bodies[Index];
				FSolverDebugBody& Seen = Ever[Index];
				Seen.Kind = KindOf(Body);
				Seen.Name = Body.Name;
				Seen.Frames += 1;
				Seen.Nearest += Body.Nearest > 0 ? 1 : 0;
				Seen.Hit += Body.Hits > 0 ? 1 : 0;
				Seen.Lag = FMath::Max(Seen.Lag, Body.Lag);
				LagByKind[Seen.Kind] = FMath::Max(LagByKind[Seen.Kind], Body.Lag);
				if (Body.bOff)
				{
					continue;
				}
				Nearest += Body.Nearest > 0 ? 1 : 0;
				Touched += Body.Hits > 0 ? 1 : 0;
				Hits += Body.Hits;
				MostMoved = FMath::Max(MostMoved, double(FVector3f::Dist(Body.Place.GetLocation(), Body.Before.GetLocation())));
				if (Body.Nearest <= 0 && !(Hair & 2))
				{
					continue;
				}
				const FLinearColor Color = Body.Hits > 0 ? Red : Body.Nearest > 0 ? HairBodyColors[Seen.Kind] : Dim(HairBodyColors[Seen.Kind]);
				const float Thickness = Body.Hits > 0 ? 0.08f : 0.f;
				const FTransform Place = FTransform(Body.Place) * ToWorld;
				if (Body.Type == 0)
				{
					Draw.Box(Place, FVector(Body.Extent) * 0.5, Color, Thickness);
				}
				else
				{
					const FVector Half = Body.Type == 2 ? Place.TransformVector(FVector(0.0, 0.0, 0.5 * Body.Extent.Y)) : FVector::ZeroVector;
					Draw.Capsule(Place.GetLocation() - Half, Place.GetLocation() + Half, Body.Extent.X, Body.Extent.X, Color, Thickness);
				}
			}
			// How far the surface of each skin sphere that acts stands out of the skin as drawn, at the sphere's nearest skin (under 0: the skin is
			// outside the sphere there, and a hair the sphere holds lies in the skin). The skin is posed on the CPU for it: with the line of numbers only
			FString Standoff;
			if (bNumbers && Secondary && Secondary->IsActive() && BodyComponent)
			{
				const FTransform ToBody = ToWorld * BodyComponent->GetComponentTransform().Inverse();
				TArray<FVector3f> Centres;
				TArray<float> Radii;
				TArray<FName> Names;
				float Largest = 0.f;
				for (const FMwhHairSimDebug::FBody& Body : Debug.Bodies)
				{
					if (Body.bSkin && !Body.bOff && Body.Nearest > 0)
					{
						Centres.Add(FVector3f(ToBody.TransformPosition(FVector(Body.Place.GetLocation()))));
						Radii.Add(Body.Extent.X);
						Names.Add(Body.Name);
						Largest = FMath::Max(Largest, Body.Extent.X);
					}
				}
				TArray<float> Signed;
				TArray<FName> Bones;
				Secondary->ProbeSkin(Centres, Largest + 4.f, Signed, Bones);
				TArray<float> Out;
				float Least = BIG_NUMBER;
				FName LeastName;
				for (int32 Index = 0; Index < Signed.Num(); ++Index)
				{
					if (Signed[Index] < BIG_NUMBER * 0.5f)
					{
						Out.Add(Signed[Index] + Radii[Index]);
						if (Out.Last() < Least)
						{
							Least = Out.Last();
							LeastName = Names[Index];
						}
					}
				}
				if (!Out.IsEmpty())
				{
					Out.Sort();
					Standoff = FString::Printf(TEXT(" skin_standoff_cm=%.2f/%.2f/%.2f(%d, least on %s)"), Out[0], Out[Out.Num() / 2], Out.Last(), Out.Num(), *LeastName.ToString());
				}
			}
			// How far the bodies' own surface stands over the skin as drawn: hair that rests on a body there rests in the air (an "invisible shoulder"). Points
			// on the surface of each sphere and capsule (mwh.Debug.HairAbove 1: of those that are some node's nearest; 2: of all) that lie in no other body, probed
			// against the posed skin: per kind the highest point over the skin (cm), how many of the kind's points stand more than a centimetre over it, and the
			// body and bone of the highest. With the line of numbers only
			if (bNumbers && Secondary && Secondary->IsActive() && BodyComponent && CVarDebugHairAbove.GetValueOnGameThread() > 0)
			{
				const bool bAll = CVarDebugHairAbove.GetValueOnGameThread() >= 2;
				const FTransform ToBody = ToWorld * BodyComponent->GetComponentTransform().Inverse();
				struct FShape { FVector3f A, B; float Radius; int32 Kind; FName Name; bool bActs; };
				TArray<FShape> Shapes;
				for (const FMwhHairSimDebug::FBody& Body : Debug.Bodies)
				{
					if (Body.bOff || Body.Type == 0)
					{
						continue;
					}
					const FTransform Place = FTransform(Body.Place) * ToBody;
					const FVector Half = Body.Type == 2 ? Place.TransformVector(FVector(0.0, 0.0, 0.5 * Body.Extent.Y)) : FVector::ZeroVector;
					Shapes.Add({ FVector3f(Place.GetLocation() - Half), FVector3f(Place.GetLocation() + Half), float(Body.Extent.X), KindOf(Body), Body.Name, bAll || Body.Nearest > 0 });
				}
				const auto Inside = [&Shapes](const FVector3f& Point)
				{
					for (const FShape& Shape : Shapes)
					{
						const FVector3f Axis = Shape.B - Shape.A;
						const float Length2 = Axis.SizeSquared();
						const float T = Length2 > 1.e-6f ? FMath::Clamp(FVector3f::DotProduct(Point - Shape.A, Axis) / Length2, 0.f, 1.f) : 0.f;
						if ((Point - (Shape.A + Axis * T)).SizeSquared() < FMath::Square(Shape.Radius - 0.05f))
						{
							return true;
						}
					}
					return false;
				};
				constexpr int32 NumWays = 40;
				TArray<FVector3f> Points;
				TArray<int32> PointShape;
				for (int32 Index = 0; Index < Shapes.Num(); ++Index)
				{
					const FShape& Shape = Shapes[Index];
					if (!Shape.bActs)
					{
						continue;
					}
					const int32 Along = Shape.A.Equals(Shape.B, 0.01f) ? 1 : 5;
					for (int32 Step = 0; Step < Along; ++Step)
					{
						const FVector3f Centre = FMath::Lerp(Shape.A, Shape.B, Along > 1 ? float(Step) / float(Along - 1) : 0.f);
						for (int32 Way = 0; Way < NumWays; ++Way)
						{
							// (a Fibonacci sphere's directions)
							const float Z = 1.f - 2.f * (float(Way) + 0.5f) / float(NumWays), Ring = FMath::Sqrt(FMath::Max(1.f - Z * Z, 0.f)), Turn = 2.399963f * float(Way);
							const FVector3f Point = Centre + FVector3f(Ring * FMath::Cos(Turn), Ring * FMath::Sin(Turn), Z) * Shape.Radius;
							if (!Inside(Point))
							{
								Points.Add(Point);
								PointShape.Add(Index);
							}
						}
					}
				}
				TArray<float> Over;
				TArray<FName> OverBones;
				Secondary->ProbeSkin(Points, 6.f, Over, OverBones);
				float Highest[HairBody_Count] = {};
				int32 Many[HairBody_Count] = {}, Probed[HairBody_Count] = {};
				FString Where[HairBody_Count];
				for (int32 Point = 0; Point < Over.Num(); ++Point)
				{
					if (Over[Point] > BIG_NUMBER * 0.5f)
					{
						continue;
					}
					const FShape& Shape = Shapes[PointShape[Point]];
					++Probed[Shape.Kind];
					Many[Shape.Kind] += Over[Point] > 1.f ? 1 : 0;
					if (Over[Point] > Highest[Shape.Kind])
					{
						Highest[Shape.Kind] = Over[Point];
						Where[Shape.Kind] = FString::Printf(TEXT("%s@%s"), *Shape.Name.ToString(), *OverBones[Point].ToString());
					}
				}
				Standoff += TEXT(" above_cm:");
				for (int32 Kind = 0; Kind < HairBody_Replaced; ++Kind)
				{
					Standoff += FString::Printf(TEXT(" %s=%.2f/%d/%d(%s)"), HairBodyNames[Kind], Highest[Kind], Many[Kind], Probed[Kind], Where[Kind].IsEmpty() ? TEXT("-") : *Where[Kind]);
				}
			}
			int32 NodesHit = 0, Nodes = 0, Steps = 0, Iterations = 0;
			int32 HitByKind[HairBody_Count] = {};
			// (nodes that may lie more than half a centimetre inside their nearest body, by its kind)
			int32 DeepByKind[HairBody_Count] = {};
			for (const FMwhHairSimDebug::FGroup& Group : Debug.Groups)
			{
				Steps = FMath::Max(Steps, Group.SubSteps);
				Iterations = FMath::Max(Iterations, Group.Iterations);
				Nodes += Group.Nodes.Num();
				for (int32 Node = 0; Node < Group.Nodes.Num(); ++Node)
				{
					if (Group.Keeps.IsValidIndex(Node) && Group.Keeps[Node] < -0.5f && Group.Body.IsValidIndex(Node) && Debug.Bodies.IsValidIndex(Group.Body[Node]))
					{
						++DeepByKind[KindOf(Debug.Bodies[Group.Body[Node]])];
					}
					if (Group.Hit.IsValidIndex(Node) && Group.Hit[Node] != 0 && Group.Body.IsValidIndex(Node) && Debug.Bodies.IsValidIndex(Group.Body[Node]))
					{
						const int32 Kind = KindOf(Debug.Bodies[Group.Body[Node]]);
						++NodesHit;
						++HitByKind[Kind];
						// (the piece of the guide that ends at the node, in the colour of its body's kind; the head's own body holds much of a groom at
						// its rest distance in every frame: those are thin)
						Draw.Line(ToWorld.TransformPosition(FVector(Group.Nodes[Node - 1])), ToWorld.TransformPosition(FVector(Group.Nodes[Node])), HairBodyColors[Kind],
							Kind == HairBody_Asset ? 0.f : 0.07f);
					}
					if ((Hair & 4) && Group.StrandSize > 0 && Node % Group.StrandSize > 1)
					{
						// (from the root on: the node behind the root is no part of the guide)
						Draw.Line(ToWorld.TransformPosition(FVector(Group.Nodes[Node - 1])), ToWorld.TransformPosition(FVector(Group.Nodes[Node])), FLinearColor(1.f, 0.85f, 0.1f));
					}
				}
			}
			Numbers += FString::Printf(TEXT(" hair_%s: steps=%d iterations=%d bodies=%d nearest=%d touched=%d hits=%d nodes=%d nodes_hit=%d by asset/capsule/skin/face=%d/%d/%d/%d body_moved_cm=%.2f lag_cm=%.3f/%.3f/%.3f/%.3f may_lie_inside=%d/%d/%d/%d%s;"),
				MwhWardrobe::SlotName(EMwhGroomSlot(Slot)), Steps, Iterations, Debug.Bodies.Num(), Nearest, Touched, Hits, Nodes, NodesHit, HitByKind[HairBody_Asset], HitByKind[HairBody_Capsule],
				HitByKind[HairBody_Skin], HitByKind[HairBody_Face], MostMoved, LagByKind[HairBody_Asset], LagByKind[HairBody_Capsule], LagByKind[HairBody_Skin], LagByKind[HairBody_Face], DeepByKind[HairBody_Asset], DeepByKind[HairBody_Capsule], DeepByKind[HairBody_Skin], DeepByKind[HairBody_Face], *Standoff);
		}
	}

	// ---- the soft tissue (its solve of this frame has ended: the component took its result before this)
	if (Tissue > 0 && Secondary && Secondary->IsActive() && BodyComponent)
	{
		const FLinearColor Blue(0.2f, 0.4f, 1.f), Grey(0.35f, 0.35f, 0.35f), Green(0.1f, 0.9f, 0.2f), Pink(1.f, 0.4f, 0.7f);
		const FTransform ToWorld = BodyComponent->GetComponentTransform();
		const FMwhSecFleshSim& Flesh = Secondary->GetFlesh();
		const TConstArrayView<FVector3f> Targets = Flesh.GetTargets(), Moved = Flesh.GetDisplacements();
		const TConstArrayView<float> Limits = Flesh.GetLimits();
		constexpr float Shown = 5.f;
		auto Place = [&](int32 Handle, float Scale) { return ToWorld.TransformPosition(FVector(Targets[Handle] + Moved[Handle] * Scale)); };
		if (Targets.Num() == Moved.Num())
		{
			for (int32 Handle = 0; Handle < Targets.Num(); ++Handle)
			{
				Draw.Cross(Place(Handle, 0.f), 0.25, Blue);
				Draw.Line(Place(Handle, 0.f), Place(Handle, Shown), Heat(Limits.IsValidIndex(Handle) && Limits[Handle] > 0.f ? Moved[Handle].Size() / Limits[Handle] : 0.f), 0.05f);
			}
			for (const FIntPoint& Edge : Flesh.GetEdges())
			{
				if (Targets.IsValidIndex(Edge.X) && Targets.IsValidIndex(Edge.Y))
				{
					Draw.Line(Place(Edge.X, Shown), Place(Edge.Y, Shown), Grey);
				}
			}
			for (const FIntPoint& Contact : Flesh.GetDebugContacts())
			{
				if (Targets.IsValidIndex(Contact.X))
				{
					Draw.Cross(Place(Contact.X, 1.f), 0.6, Red);
				}
			}
		}
		for (const FMwhSecFleshSim::FCapsule& Capsule : Flesh.GetCapsules())
		{
			if (Capsule.bValid)
			{
				Draw.Capsule(ToWorld.TransformPosition(FVector(Capsule.A)), ToWorld.TransformPosition(FVector(Capsule.B)), Capsule.RadiusA, Capsule.RadiusB, Green);
			}
		}
		for (const FVector3f& Point : Flesh.GetDebugLimbPoints())
		{
			Draw.Cross(ToWorld.TransformPosition(FVector(Point)), 0.4, Pink);
		}
		if (Tissue >= 2)
		{
			// every collider fitted to the body at hand (what the hair and the cloth are given of them is the other views')
			for (const FMwhSecBodyCapsule& Capsule : Secondary->GetBodyCapsules())
			{
				const int32 Bone = BodyComponent->GetBoneIndex(Capsule.Bone);
				if (Bone != INDEX_NONE)
				{
					const FTransform BoneToWorld = BodyComponent->GetBoneTransform(Bone);
					Draw.Capsule(BoneToWorld.TransformPosition(FVector(Capsule.A)), BoneToWorld.TransformPosition(FVector(Capsule.B)), Capsule.RadiusA, Capsule.RadiusB, Dim(Green));
				}
			}
		}
		if (bNumbers)
		{
			// (per soft region: the farthest a handle is from its skin, cm / the largest share of a handle's limit / the fastest one against its skin, cm/s / how far up its deepest handle is, cm)
			const FMwhSecFleshStats Stats = Secondary->GetStats().Flesh;
			Numbers += FString::Printf(TEXT(" tissue: steps=%d iterations=%d handles=%d contacts=%d limb_contacts=%d limb_depth_cm=%.2f max_cm=%.3f speed=%.1f jumps=%d body_speed=%.0f body_accel=%.0f solve_ms=%.3f"),
				Stats.SubSteps, Stats.Iterations, Stats.Handles, Stats.Contacts, Stats.LimbContacts, Stats.LimbDepth, Stats.MaxDisplacement, Stats.MaxSpeed, Stats.PoseJumps, Stats.MotionSpeed,
				Stats.MotionAcceleration, Stats.SolveMs);
				// (the limb fix: the deepest an arm point lay under what the skin, or the worn garment, lets it, before and after the fix; cm, the worse arm)
				if (const UMwhAnimInstance* BodyAnimNow = BodyAnim())
				{
					const FMwhLimbFixStats& Limb = BodyAnimNow->GetLimbFixStats();
					Numbers += FString::Printf(TEXT(" limb_fix_cm=%.2f/%.2f"), FMath::Max(Limb.Deepest[0].load(), Limb.Deepest[1].load()), FMath::Max(Limb.Residual[0].load(), Limb.Residual[1].load()));
				}
			for (const FMwhSecRegionState& Region : Secondary->GetRegionStates())
			{
				Numbers += FString::Printf(TEXT(" %s=%.3f/%.2f/%.1f/%.3f"), *Region.Name.ToString(), Region.MaxDisplacement, Region.LimitShare, Region.MaxSpeed, Region.ApexDisplacement.Z);
				// (and where the region's apex is shown against its skin, the body's space: across, front to back, up)
				Numbers += FString::Printf(TEXT(" apex_%s=%.2f/%.2f/%.2f"), *Region.Name.ToString(), Region.ApexDisplacement.X, Region.ApexDisplacement.Y, Region.ApexDisplacement.Z);
				// (the lift of slow motion: the gain on the slow part of the body's push, and that part's level as held, cm/s2)
				Numbers += FString::Printf(TEXT(" lift_%s=%.2f/%.0f"), *Region.Name.ToString(), Region.Lift, Region.LiftLevel);
				// (how much the region's volume differs from its own as shown, a share of it)
				Numbers += FString::Printf(TEXT(" vol_%s=%.4f"), *Region.Name.ToString(), Region.VolumeChange);
				// (the volume step, where a region has one: the drawn volume's first-order change before it and after it, shares of the region's volume, and the flank's way, cm)
				if (Region.NeckMove != 0.f || Region.DrawnVolumeBefore != 0.f)
				{
					Numbers += FString::Printf(TEXT(" drawn_%s=%.4f/%.4f neck_%s=%.3f"), *Region.Name.ToString(), Region.DrawnVolumeBefore, Region.DrawnVolumeChange, *Region.Name.ToString(), Region.NeckMove);
				}
				// (the fold of the trunk, where a region answers it: how far it is asked to stand out for the height its pose took, cm as a mean over its skin)
				if (Region.PoseBulge != 0.f)
				{
					Numbers += FString::Printf(TEXT(" fold_%s=%.3f"), *Region.Name.ToString(), Region.PoseBulge);
				}
			}
			// (the handle farthest from its skin: which, how far along the skin's normal (negative: pressed in) and across it, the tissue's depth under it; cm)
			const TConstArrayView<FVector3f> SkinNormals = Flesh.GetNormals();
			const TConstArrayView<float> Depths = Flesh.GetDepths();
			int32 Top = INDEX_NONE;
			for (int32 Handle = 0; Handle < Moved.Num(); ++Handle)
			{
				Top = Top == INDEX_NONE || Moved[Handle].SizeSquared() > Moved[Top].SizeSquared() ? Handle : Top;
			}
			if (Moved.IsValidIndex(Top) && SkinNormals.IsValidIndex(Top) && Depths.IsValidIndex(Top))
			{
				const float Along = FVector3f::DotProduct(Moved[Top], SkinNormals[Top]);
				Numbers += FString::Printf(TEXT(" top=%d top_normal=%.3f top_across=%.3f top_depth=%.2f"), Top, Along, (Moved[Top] - SkinNormals[Top] * Along).Size(), Depths[Top]);
			}
			Numbers += TEXT(";");
		}
	}

	// ---- the worn garment's cloth: what it was given to meet this frame, and its simulation mesh as simulated (the first garment with cloth: the
	// top's, else the bottom's; mwh.Debug.ClothLayer picks one)
	int32 ClothLayer = CVarDebugClothLayer.GetValueOnGameThread();
	if (ClothLayer < 0 || ClothLayer >= MwhWardrobe::NumOutfitLayers)
	{
		ClothLayer = 0;
		for (int32 Layer = MwhWardrobe::NumOutfitLayers - 1; Layer >= 0; --Layer)
		{
			const USkeletalMeshComponent* C = OutfitLayers[Layer].OutfitComponent;
			ClothLayer = C && C->GetSkeletalMeshAsset() && !C->GetSkeletalMeshAsset()->GetMeshClothingAssets().IsEmpty() ? Layer : ClothLayer;
		}
	}
	FScopedOutfitLayer ClothScope(*this, ClothLayer);
	if (Cloth > 0 && OL->OutfitComponent && OL->OutfitComponent->GetSkeletalMeshAsset())
	{
		const FLinearColor Yellow(1.f, 0.85f, 0.1f), Orange(1.f, 0.45f, 0.f), White(0.9f, 0.9f, 0.9f), Blue(0.2f, 0.4f, 1.f);
		const FTransform ToWorld = OL->OutfitComponent->GetComponentTransform();
		int32 Spheres = 0, Capsules = 0, Particles = 0, Free = 0;
		if (const FClothCollisionData* Given = Secondary ? Secondary->GetClothCollisions(OL->OutfitComponent) : nullptr)
		{
			TBitArray<> Joined(false, Given->Spheres.Num());
			for (const FClothCollisionPrim_SphereConnection& Pair : Given->SphereConnections)
			{
				const FClothCollisionPrim_Sphere& A = Given->Spheres[Pair.SphereIndices[0]];
				const FClothCollisionPrim_Sphere& B = Given->Spheres[Pair.SphereIndices[1]];
				Draw.Capsule(ToWorld.TransformPosition(A.LocalPosition), ToWorld.TransformPosition(B.LocalPosition), A.Radius, B.Radius, Yellow);
				Joined[Pair.SphereIndices[0]] = true;
				Joined[Pair.SphereIndices[1]] = true;
				++Capsules;
			}
			for (int32 Index = 0; Index < Given->Spheres.Num(); ++Index)
			{
				if (!Joined[Index])
				{
					// (a ball alone: one that goes with a soft region's tissue, or a finger's)
					Draw.Sphere(ToWorld.TransformPosition(Given->Spheres[Index].LocalPosition), Given->Spheres[Index].Radius, Orange);
					++Spheres;
				}
			}
		}
		const TMap<int32, FClothSimulData>& Simulated = OL->OutfitComponent->GetCurrentClothingData_AnyThread();
		const auto& Assets = OL->OutfitComponent->GetSkeletalMeshAsset()->GetMeshClothingAssets();
		// (the free particles in the body's space, for the line of numbers: against the body's skin as drawn)
		const bool bProbe = bNumbers && Secondary && Secondary->IsActive() && BodyComponent;
		const FTransform ToBody = BodyComponent ? BodyComponent->GetComponentTransform().Inverse() : FTransform::Identity;
		TArray<FVector3f> Probed, ProbedPose;
		// Each free particle against its skinned place (the garment's pose of this frame, skinned as the cloth's own animation target is), and against
		// the colliders the cloth was given (all in the outfit component's space)
		TArray<FMatrix44f> RefToLocals;
		OL->OutfitComponent->GetCurrentRefToLocalMatrices(RefToLocals, OL->OutfitComponent->GetPredictedLODLevel());
		TArray<FVector3f> Skinned, SkinnedNormals, Offsets;
		const FClothCollisionData* Met = Secondary ? Secondary->GetClothCollisions(OL->OutfitComponent) : nullptr;
		auto DepthInCollider = [Met](const FVector& P)
		{
			double Deepest = 0.0;
			if (Met)
			{
				TBitArray<> Joined(false, Met->Spheres.Num());
				for (const FClothCollisionPrim_SphereConnection& Link : Met->SphereConnections)
				{
					const FClothCollisionPrim_Sphere& A = Met->Spheres[Link.SphereIndices[0]];
					const FClothCollisionPrim_Sphere& B = Met->Spheres[Link.SphereIndices[1]];
					const FVector Axis = B.LocalPosition - A.LocalPosition;
					const double T = FMath::Clamp(FVector::DotProduct(P - A.LocalPosition, Axis) / FMath::Max(Axis.SizeSquared(), 1.e-6), 0.0, 1.0);
					Deepest = FMath::Max(Deepest, FMath::Lerp(double(A.Radius), double(B.Radius), T) - FVector::Dist(P, A.LocalPosition + Axis * T));
					Joined[Link.SphereIndices[0]] = true;
					Joined[Link.SphereIndices[1]] = true;
				}
				for (int32 Index = 0; Index < Met->Spheres.Num(); ++Index)
				{
					if (!Joined[Index])
					{
						Deepest = FMath::Max(Deepest, double(Met->Spheres[Index].Radius) - FVector::Dist(P, Met->Spheres[Index].LocalPosition));
					}
				}
			}
			return float(Deepest);
		};
		TArray<FVector3f> Steps, NewPlaces[2], NewBends[2];
		int32 InCollider = 0, Flips = 0, WayFlips[2] = { 0, 0 };
		float OffsetSum = 0.f, OffsetMost = 0.f, ReachMost = 0.f, ColliderDeepest = 0.f;
		for (const TPair<int32, FClothSimulData>& Pair : Simulated)
		{
			const UClothingAssetCommon* Asset = Assets.IsValidIndex(Pair.Key) ? Cast<UClothingAssetCommon>(Assets[Pair.Key]) : nullptr;
			if (!Asset || Asset->LodData.IsEmpty())
			{
				continue;
			}
			const FClothPhysicalMeshData& Physical = Asset->LodData[0].PhysicalMeshData;
			const FPointWeightMap* Limits = Physical.FindWeightMap(EWeightMapTargetCommon::MaxDistance);
			const auto& Positions = Pair.Value.Positions;
			// (a particle the garment holds: one with less than a millimetre of freedom, which the engine draws from its skinned place)
			auto IsFree = [Limits](uint32 Particle) { return !Limits || !Limits->Values.IsValidIndex(int32(Particle)) || Limits->Values[Particle] >= 0.1f; };
			auto At = [&](uint32 Particle) { return Pair.Value.Transform.TransformPosition(FVector(Positions[Particle])); };
			ClothingMeshUtils::SkinPhysicsMesh(Asset->UsedBoneIndices, Physical, FTransform::Identity, RefToLocals.GetData(), RefToLocals.Num(), Skinned, SkinnedNormals);
			Particles += Positions.Num();
			for (int32 Particle = 0; Particle < Positions.Num(); ++Particle)
			{
				if (IsFree(uint32(Particle)))
				{
					++Free;
					const FVector InWorld = At(uint32(Particle));
					if (bProbe)
					{
						Probed.Add(FVector3f(ToBody.TransformPosition(InWorld)));
						ProbedPose.Add(Skinned.IsValidIndex(Particle) ? FVector3f(ToBody.TransformPosition(ToWorld.TransformPosition(FVector(Skinned[Particle])))) : Probed.Last());
					}
					const FVector InOutfit = ToWorld.InverseTransformPosition(InWorld);
					const FVector3f Offset = Skinned.IsValidIndex(Particle) ? FVector3f(InOutfit) - Skinned[Particle] : FVector3f::ZeroVector;
					const float Size = Offset.Size();
					const float Reach = Limits && Limits->Values.IsValidIndex(Particle) && Limits->Values[Particle] > 0.f ? Size / Limits->Values[Particle] : 0.f;
					OffsetSum += Size;
					OffsetMost = FMath::Max(OffsetMost, Size);
					ReachMost = FMath::Max(ReachMost, Reach);
					FVector3f Step = FVector3f::ZeroVector;
					if (SolverDebugClothOffsets.IsValidIndex(Offsets.Num()))
					{
						Step = Offset - SolverDebugClothOffsets[Offsets.Num()];
						SolverDebugClothStep = FMath::Max(SolverDebugClothStep, Step.Size());
						// (a particle that goes back on its last frame's way, half a millimetre or more each time: a jitter, not a swing)
						const FVector3f Before = SolverDebugClothSteps.IsValidIndex(Offsets.Num()) ? SolverDebugClothSteps[Offsets.Num()] : FVector3f::ZeroVector;
						Flips += Step.Size() > 0.05f && Before.Size() > 0.05f && FVector3f::DotProduct(Step, Before) < -0.5f * Step.Size() * Before.Size() ? 1 : 0;
					}
					// (the same of the particle's own way through the garment's space, and of its skinned place's: a clip keyed at 30 a second and played at 60 moves
					// every skinned point in straight pieces, so a cloth that moves smoothly steps against its skinned place every other frame without a jitter of its own)
					const int32 Slot = Offsets.Num();
					const FVector3f Places[2] = { FVector3f(InOutfit), Skinned.IsValidIndex(Particle) ? Skinned[Particle] : FVector3f(InOutfit) };
					for (int32 Kind = 0; Kind < 2; ++Kind)
					{
						const TArray<FVector3f>& Last = SolverDebugClothPlaces[Kind][0];
						const TArray<FVector3f>& Before = SolverDebugClothPlaces[Kind][1];
						const TArray<FVector3f>& Bends = SolverDebugClothPlaces[Kind][2];
						FVector3f Bend = FVector3f::ZeroVector;
						if (Last.IsValidIndex(Slot) && Before.IsValidIndex(Slot))
						{
							Bend = Places[Kind] - Last[Slot] * 2.f + Before[Slot];
							const FVector3f Earlier = Bends.IsValidIndex(Slot) ? Bends[Slot] : FVector3f::ZeroVector;
							WayFlips[Kind] += Bend.Size() > 0.05f && Earlier.Size() > 0.05f && FVector3f::DotProduct(Bend, Earlier) < -0.5f * Bend.Size() * Earlier.Size() ? 1 : 0;
						}
						NewPlaces[Kind].Add(Places[Kind]);
						NewBends[Kind].Add(Bend);
					}
					Offsets.Add(Offset);
					Steps.Add(Step);
					const float Inside = DepthInCollider(InOutfit);
					InCollider += Inside > 0.1f ? 1 : 0;
					ColliderDeepest = FMath::Max(ColliderDeepest, Inside);
					if (Cloth >= 2 && Skinned.IsValidIndex(Particle))
					{
						Draw.Line(ToWorld.TransformPosition(FVector(Skinned[Particle])), InWorld, Heat(Reach), 0.05f);
						if (Inside > 0.1f)
						{
							Draw.Cross(InWorld, 0.5, Red);
						}
					}
				}
			}
			for (int32 Index = 0; Index + 2 < Physical.Indices.Num(); Index += 3)
			{
				for (int32 Side = 0; Side < 3; ++Side)
				{
					const uint32 A = Physical.Indices[Index + Side], B = Physical.Indices[Index + (Side + 1) % 3];
					// (each edge once)
					if (A < B && Positions.IsValidIndex(int32(B)))
					{
						Draw.Line(At(A), At(B), IsFree(A) || IsFree(B) ? White : Blue);
					}
				}
			}
		}
		// (the next frame's steps are against this frame's offsets; a garment with another count of free particles starts anew)
		Swap(SolverDebugClothOffsets, Offsets);
		Swap(SolverDebugClothSteps, Steps);
		SolverDebugClothFlips = FMath::Max(SolverDebugClothFlips, Flips);
		for (int32 Kind = 0; Kind < 2; ++Kind)
		{
			SolverDebugClothPlaces[Kind][1] = MoveTemp(SolverDebugClothPlaces[Kind][0]);
			SolverDebugClothPlaces[Kind][0] = MoveTemp(NewPlaces[Kind]);
			SolverDebugClothPlaces[Kind][2] = MoveTemp(NewBends[Kind]);
			SolverDebugClothWayFlips[Kind] = FMath::Max(SolverDebugClothWayFlips[Kind], WayFlips[Kind]);
		}
		float LagBones = 0.f, LagTissue = 0.f;
		if (Secondary)
		{
			Secondary->GetClothLag(OL->OutfitComponent, LagBones, LagTissue);
		}
		SolverDebugClothLag[0] = FMath::Max(SolverDebugClothLag[0], LagBones);
		SolverDebugClothLag[1] = FMath::Max(SolverDebugClothLag[1], LagTissue);
		if (bNumbers)
		{
			// free particles: how far from their skinned place (mean, most; cm), the largest share of a particle's own limit, the largest change of that offset in one frame
			// since the last line (cm: a still body's cloth that jitters, a pop), the most particles in a frame that went back on their way of the frame before (against the skinned place; then: whose own path bent back on its last bend, and whose skinned place's did), those more than a millimetre inside a collider the cloth was given and the deepest (cm);
			// the largest distance since the last line between a collider as given and where the frame's ticks left its bone, and its tissue (cm); the solver's work
			int32 Iterations = 0, SubSteps = 0, ConfigIterations = -1, ConfigMost = -1, ConfigDivisions = -1;
			float Ms = 0.f;
			for (const FClothingSimulationInstance& Instance : OL->OutfitComponent->GetClothingSimulationInstances())
			{
				if (const IClothingSimulationInterface* Simulation = Instance.GetClothingSimulation())
				{
					Iterations = FMath::Max(Iterations, Simulation->GetNumIterations());
					SubSteps = FMath::Max(SubSteps, Simulation->GetNumSubsteps());
					Ms += Simulation->GetSimulationTime();
				}
			}
			for (const UClothingAssetBase* Base : Assets)
			{
				if (const UClothingAssetCommon* Asset = Cast<UClothingAssetCommon>(Base))
				{
					for (const TPair<FName, TObjectPtr<UClothConfigBase>>& Config : Asset->ClothConfigs)
					{
						if (Config.Value && ConfigInt(Config.Value, TEXT("SubdivisionCount")) >= 0)
						{
							ConfigIterations = ConfigInt(Config.Value, TEXT("IterationCount"));
							ConfigMost = ConfigInt(Config.Value, TEXT("MaxIterationCount"));
							ConfigDivisions = ConfigInt(Config.Value, TEXT("SubdivisionCount"));
						}
					}
				}
			}
			Numbers += FString::Printf(TEXT(" cloth: capsules=%d balls=%d particles=%d free=%d blend=%.2f off_mean_cm=%.3f off_max_cm=%.3f reach=%.2f step_max_cm=%.3f flips=%d way_flips=%d pose_flips=%d in_collider=%d collider_cm=%.2f "
				"lag_cm=%.3f tissue_lag_cm=%.3f iterations=%d substeps=%d config=%d/%d/%d ms=%.3f"), Capsules, Spheres, Particles, Free, OL->OutfitComponent->ClothBlendWeight,
				Free > 0 ? OffsetSum / float(Free) : 0.f, OffsetMost, ReachMost, SolverDebugClothStep, SolverDebugClothFlips, SolverDebugClothWayFlips[0], SolverDebugClothWayFlips[1], InCollider, ColliderDeepest, SolverDebugClothLag[0], SolverDebugClothLag[1], Iterations, SubSteps,
				ConfigIterations, ConfigMost, ConfigDivisions, Ms);
			SolverDebugClothStep = 0.f;
			SolverDebugClothFlips = 0;
			SolverDebugClothWayFlips[0] = SolverDebugClothWayFlips[1] = 0;
			SolverDebugClothLag[0] = SolverDebugClothLag[1] = 0.f;
		}
		if (bProbe)
		{
			// (the skin is posed on the CPU for it, the tissue's displacement included: with the line of numbers only)
			TArray<float> Signed;
			TArray<FName> Bones;
			// (and each particle's skinned place: one that is in the skin there too is the garment's fit in the pose, not the cloth's doing)
			TArray<float> PoseSigned;
			TArray<FName> PoseBones;
			Secondary->ProbeSkin(ProbedPose, 3.f, PoseSigned, PoseBones);
			Secondary->ProbeSkin(Probed, 3.f, Signed, Bones);
			int32 Inside = 0, Deep = 0, InLimb = 0, ByCloth = 0;
			float Worst = 0.f;
			FName WorstBone;
			for (int32 Index = 0; Index < Signed.Num(); ++Index)
			{
				if (Signed[Index] < -0.3f)
				{
					++Inside;
					ByCloth += PoseSigned.IsValidIndex(Index) && PoseSigned[Index] >= -0.3f ? 1 : 0;
					// (the skin of an arm or a hand that swings through the cloth, not the trunk's under it)
					const FString Bone = Bones[Index].ToString();
					InLimb += Bone.Contains(TEXT("arm")) || Bone.Contains(TEXT("hand")) || Bone.Contains(TEXT("metacarpal")) || Bone.Contains(TEXT("thumb")) || Bone.Contains(TEXT("index"))
						|| Bone.Contains(TEXT("middle")) || Bone.Contains(TEXT("ring")) || Bone.Contains(TEXT("pinky")) ? 1 : 0;
					Deep += Signed[Index] < -1.f ? 1 : 0;
					if (Signed[Index] < Worst)
					{
						Worst = Signed[Index];
						WorstBone = Bones[Index];
					}
				}
			}
			Numbers += FString::Printf(TEXT(" in_skin=%d in_limb=%d by_cloth=%d deep=%d worst_cm=%.2f worst_bone=%s"), Inside, InLimb, ByCloth, Deep, Worst, *WorstBone.ToString());
		}
		Numbers += TEXT(";");
	}

	SolverDebugLines->Flush();
	if (CVarDebugDraw.GetValueOnGameThread() != 0)
	{
		SolverDebugLines->DrawLines(Draw.Lines);
	}
	++SolverDebugFrame;
	if (bNumbers && !Numbers.IsEmpty())
	{
		// (with the game's time, the clip on the body and its time: a test lays the lines of two runs side by side)
		const FString Clip = AnimLibrary && AnimLibrary->Clips.IsValidIndex(PreviewClip) ? AnimLibrary->Clips[PreviewClip].Name : FString(TEXT("-"));
		// (and the trunk's own motion, which the tissue answers: the chest's and the pelvis' place in the body's space, cm; a clip keeps the root at the origin)
		FString Trunk;
		if (BodyComponent)
		{
			const TArray<FTransform>& Bones = BodyComponent->GetComponentSpaceTransforms();
			const int32 Chest = BodyComponent->GetBoneIndex(TEXT("spine_04")), Pelvis = BodyComponent->GetBoneIndex(TEXT("pelvis"));
			if (Bones.IsValidIndex(Chest) && Bones.IsValidIndex(Pelvis))
			{
				const FVector C = Bones[Chest].GetTranslation(), P = Bones[Pelvis].GetTranslation();
				const FVector Up = Bones[Chest].GetRotation().RotateVector(FVector::UpVector), Fwd = Bones[Chest].GetRotation().RotateVector(FVector::ForwardVector);
				Trunk = FString::Printf(TEXT(" chest=%.2f/%.2f/%.2f pelvis_z=%.2f chest_axes=%.3f/%.3f/%.3f/%.3f/%.3f/%.3f dt=%.4f"), C.X, C.Y, C.Z, P.Z, Up.X, Up.Y, Up.Z, Fwd.X, Fwd.Y, Fwd.Z,
					World->GetDeltaSeconds());
			}
		}
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_DEBUG_SOLVERS lines=%d t=%.3f clip=%s ct=%.3f%s%s"), Draw.Lines.Num(), World->GetTimeSeconds(), *Clip, AnimTime, *Trunk, *Numbers.LeftChop(1)));
	}
}

void AMwhLiveFace::LogSolverDebugBodies()
{
	// Per groom and kind of body: how many there are, how many were some node's nearest in at least one frame, how many pushed a node in at
	// least one (a body that is never the nearest costs every node a distance test each frame and never acts), and how far the solve's place of
	// one was at most from its bone once the frame's ticks had run
	for (int32 Slot = 0; Slot < SolverDebugBodies.Num(); ++Slot)
	{
		const TArray<FSolverDebugBody>& Ever = SolverDebugBodies[Slot];
		if (Ever.IsEmpty())
		{
			continue;
		}
		FString Line;
		int32 Frames = 0;
		for (int32 Kind = 0; Kind < HairBody_Count; ++Kind)
		{
			int32 Count = 0, Nearest = 0, Hit = 0;
			float Lag = 0.f;
			for (const FSolverDebugBody& Body : Ever)
			{
				if (Body.Kind == Kind)
				{
					++Count;
					Nearest += Body.Nearest > 0 ? 1 : 0;
					Hit += Body.Hit > 0 ? 1 : 0;
					Lag = FMath::Max(Lag, Body.Lag);
					Frames = FMath::Max(Frames, Body.Frames);
				}
			}
			if (Count > 0)
			{
				Line += FString::Printf(TEXT(" %s=%d/%d/%d/%.3f"), HairBodyNames[Kind], Count, Nearest, Hit, Lag);
			}
		}
		// which bodies pushed, by name (a kind's spheres on one bone count together), with the frames each did: the most first
		TMap<FName, int32> Pushed;
		for (const FSolverDebugBody& Body : Ever)
		{
			if (Body.Hit > 0)
			{
				int32& Most = Pushed.FindOrAdd(Body.Name);
				Most = FMath::Max(Most, Body.Hit);
			}
		}
		Pushed.ValueSort([](int32 A, int32 B) { return A > B; });
		FString Names;
		int32 Listed = 0;
		for (const TPair<FName, int32>& Pair : Pushed)
		{
			if (++Listed > 12)
			{
				Names += FString::Printf(TEXT(",+%d"), Pushed.Num() - 12);
				break;
			}
			Names += FString::Printf(TEXT("%s%s:%d"), Names.IsEmpty() ? TEXT("") : TEXT(","), *Pair.Key.ToString(), Pair.Value);
		}
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_DEBUG_HAIR_BODIES slot=%s frames=%d%s (per kind: bodies / ever a node's nearest / ever pushed a node / the largest lag behind its bone, cm) pushed=%s"), MwhWardrobe::SlotName(EMwhGroomSlot(Slot)),
			Frames, *Line, Names.IsEmpty() ? TEXT("none") : *Names));
	}
}
