// Follows Epic's own code or material graph step by step: under Epic's terms (the Unreal Engine EULA), not under this repository's MIT licence (LICENSE).
#pragma once

#include "CoreMinimal.h"
#include "Math/VectorRegister.h"

/**
 * Four floats at once (four strands side by side), on the engine's vector register: SSE on x64, WebAssembly SIMD128 on the
 * web (through the engine's SSE mapping), NEON on ARM. The solver's inner loops are written once on these types.
 */
namespace MwhHair
{
	constexpr int32 WideCount = 4;

	struct FWide
	{
		VectorRegister4Float V;

		FWide() = default;
		FORCEINLINE FWide(VectorRegister4Float In) : V(In) {}
		FORCEINLINE explicit FWide(float In) : V(VectorSetFloat1(In)) {}

		static FORCEINLINE FWide Zero() { return FWide(VectorZeroFloat()); }
		static FORCEINLINE FWide One() { return FWide(VectorOneFloat()); }
		static FORCEINLINE FWide Load(const float* In) { return FWide(VectorLoad(In)); }
		static FORCEINLINE FWide Make(float A, float B, float C, float D) { return FWide(MakeVectorRegisterFloat(A, B, C, D)); }
		FORCEINLINE void Store(float* Out) const { VectorStore(V, Out); }
		FORCEINLINE float Lane(int32 Index) const
		{
			alignas(16) float Values[4];
			VectorStoreAligned(V, Values);
			return Values[Index];
		}
		FORCEINLINE void SetLane(int32 Index, float Value)
		{
			alignas(16) float Values[4];
			VectorStoreAligned(V, Values);
			Values[Index] = Value;
			V = VectorLoadAligned(Values);
		}
	};

	/** A comparison's result: all bits set in the lanes where it holds */
	using FMask = VectorRegister4Float;

	FORCEINLINE FWide operator+(FWide A, FWide B) { return FWide(VectorAdd(A.V, B.V)); }
	FORCEINLINE FWide operator-(FWide A, FWide B) { return FWide(VectorSubtract(A.V, B.V)); }
	FORCEINLINE FWide operator*(FWide A, FWide B) { return FWide(VectorMultiply(A.V, B.V)); }
	FORCEINLINE FWide operator/(FWide A, FWide B) { return FWide(VectorDivide(A.V, B.V)); }
	FORCEINLINE FWide operator-(FWide A) { return FWide(VectorNegate(A.V)); }
	FORCEINLINE FWide& operator+=(FWide& A, FWide B) { A.V = VectorAdd(A.V, B.V); return A; }
	FORCEINLINE FWide& operator-=(FWide& A, FWide B) { A.V = VectorSubtract(A.V, B.V); return A; }
	FORCEINLINE FWide& operator*=(FWide& A, FWide B) { A.V = VectorMultiply(A.V, B.V); return A; }
	FORCEINLINE FWide operator*(FWide A, float B) { return FWide(VectorMultiply(A.V, VectorSetFloat1(B))); }
	FORCEINLINE FWide operator*(float A, FWide B) { return FWide(VectorMultiply(VectorSetFloat1(A), B.V)); }

	FORCEINLINE FWide Min(FWide A, FWide B) { return FWide(VectorMin(A.V, B.V)); }
	FORCEINLINE FWide Max(FWide A, FWide B) { return FWide(VectorMax(A.V, B.V)); }
	FORCEINLINE FWide Abs(FWide A) { return FWide(VectorAbs(A.V)); }
	FORCEINLINE FWide Sqrt(FWide A) { return FWide(VectorSqrt(A.V)); }

	FORCEINLINE FMask Greater(FWide A, FWide B) { return VectorCompareGT(A.V, B.V); }
	FORCEINLINE FMask GreaterEqual(FWide A, FWide B) { return VectorCompareGE(A.V, B.V); }
	FORCEINLINE FMask Less(FWide A, FWide B) { return VectorCompareLT(A.V, B.V); }
	FORCEINLINE FMask And(FMask A, FMask B) { return VectorBitwiseAnd(A, B); }
	FORCEINLINE FMask Or(FMask A, FMask B) { return VectorBitwiseOr(A, B); }
	/** Where the mask holds A, elsewhere B */
	FORCEINLINE FWide Select(FMask Mask, FWide A, FWide B) { return FWide(VectorSelect(Mask, A.V, B.V)); }
	FORCEINLINE bool Any(FMask Mask) { return VectorMaskBits(Mask) != 0; }
	FORCEINLINE bool All(FMask Mask) { return VectorMaskBits(Mask) == 0xF; }

	struct FWide3
	{
		FWide X, Y, Z;

		FWide3() = default;
		FORCEINLINE FWide3(FWide InX, FWide InY, FWide InZ) : X(InX), Y(InY), Z(InZ) {}
		FORCEINLINE explicit FWide3(const FVector3f& In) : X(In.X), Y(In.Y), Z(In.Z) {}
		static FORCEINLINE FWide3 Zero() { return FWide3(FWide::Zero(), FWide::Zero(), FWide::Zero()); }
		FORCEINLINE FVector3f Lane(int32 Index) const { return FVector3f(X.Lane(Index), Y.Lane(Index), Z.Lane(Index)); }
		FORCEINLINE void SetLane(int32 Index, const FVector3f& Value)
		{
			X.SetLane(Index, Value.X);
			Y.SetLane(Index, Value.Y);
			Z.SetLane(Index, Value.Z);
		}
	};

	FORCEINLINE FWide3 operator+(const FWide3& A, const FWide3& B) { return FWide3(A.X + B.X, A.Y + B.Y, A.Z + B.Z); }
	FORCEINLINE FWide3 operator-(const FWide3& A, const FWide3& B) { return FWide3(A.X - B.X, A.Y - B.Y, A.Z - B.Z); }
	FORCEINLINE FWide3 operator-(const FWide3& A) { return FWide3(-A.X, -A.Y, -A.Z); }
	FORCEINLINE FWide3 operator*(const FWide3& A, FWide B) { return FWide3(A.X * B, A.Y * B, A.Z * B); }
	FORCEINLINE FWide3 operator*(FWide A, const FWide3& B) { return FWide3(A * B.X, A * B.Y, A * B.Z); }
	FORCEINLINE FWide3 operator*(const FWide3& A, const FWide3& B) { return FWide3(A.X * B.X, A.Y * B.Y, A.Z * B.Z); }
	FORCEINLINE FWide3& operator+=(FWide3& A, const FWide3& B) { A.X += B.X; A.Y += B.Y; A.Z += B.Z; return A; }
	FORCEINLINE FWide3& operator-=(FWide3& A, const FWide3& B) { A.X -= B.X; A.Y -= B.Y; A.Z -= B.Z; return A; }
	FORCEINLINE FWide Dot(const FWide3& A, const FWide3& B) { return A.X * B.X + A.Y * B.Y + A.Z * B.Z; }
	FORCEINLINE FWide3 Cross(const FWide3& A, const FWide3& B)
	{
		return FWide3(A.Y * B.Z - A.Z * B.Y, A.Z * B.X - A.X * B.Z, A.X * B.Y - A.Y * B.X);
	}
	FORCEINLINE FWide Length(const FWide3& A) { return Sqrt(Dot(A, A)); }
	FORCEINLINE FWide3 Select(FMask Mask, const FWide3& A, const FWide3& B) { return FWide3(Select(Mask, A.X, B.X), Select(Mask, A.Y, B.Y), Select(Mask, A.Z, B.Z)); }
	/** A / |A| as a shader's normalize: no guard (a zero vector gives non-finite lanes, which the callers mask out) */
	FORCEINLINE FWide3 Normalize(const FWide3& A) { return A * (FWide::One() / Length(A)); }
	/** A / |A|, or zero where |A| is zero */
	FORCEINLINE FWide3 SafeNormalize(const FWide3& A)
	{
		const FWide Len = Length(A);
		return Select(Greater(Len, FWide::Zero()), A * (FWide::One() / Len), FWide3::Zero());
	}

	/** Quaternions as the Niagara groom solver's shaders use them (x, y, z, w) */
	struct FWideQuat
	{
		FWide X, Y, Z, W;

		FWideQuat() = default;
		FORCEINLINE FWideQuat(FWide InX, FWide InY, FWide InZ, FWide InW) : X(InX), Y(InY), Z(InZ), W(InW) {}
		FORCEINLINE FWideQuat(const FWide3& Xyz, FWide InW) : X(Xyz.X), Y(Xyz.Y), Z(Xyz.Z), W(InW) {}
		static FORCEINLINE FWideQuat Identity() { return FWideQuat(FWide::Zero(), FWide::Zero(), FWide::Zero(), FWide::One()); }
		FORCEINLINE FWide3 Xyz() const { return FWide3(X, Y, Z); }
		FORCEINLINE FQuat4f Lane(int32 Index) const { return FQuat4f(X.Lane(Index), Y.Lane(Index), Z.Lane(Index), W.Lane(Index)); }
		FORCEINLINE void SetLane(int32 Index, const FQuat4f& Value)
		{
			X.SetLane(Index, Value.X);
			Y.SetLane(Index, Value.Y);
			Z.SetLane(Index, Value.Z);
			W.SetLane(Index, Value.W);
		}
	};

	FORCEINLINE FWideQuat Select(FMask Mask, const FWideQuat& A, const FWideQuat& B)
	{
		return FWideQuat(Select(Mask, A.X, B.X), Select(Mask, A.Y, B.Y), Select(Mask, A.Z, B.Z), Select(Mask, A.W, B.W));
	}

	FORCEINLINE FWideQuat NormalizeQuat(const FWideQuat& Q)
	{
		const FWide SquaredNorm = Q.X * Q.X + Q.Y * Q.Y + Q.Z * Q.Z + Q.W * Q.W;
		const FWide Inv = FWide::One() / Sqrt(SquaredNorm);
		return Select(GreaterEqual(SquaredNorm, FWide(1e-8f)), FWideQuat(Q.X * Inv, Q.Y * Inv, Q.Z * Inv, Q.W * Inv), FWideQuat::Identity());
	}

	FORCEINLINE FWideQuat MultiplyQuat(const FWideQuat& A, const FWideQuat& B)
	{
		const FWide3 Axyz = A.Xyz();
		const FWide3 Bxyz = B.Xyz();
		return FWideQuat(Bxyz * A.W + Axyz * B.W + Cross(Axyz, Bxyz), A.W * B.W - Dot(Axyz, Bxyz));
	}

	FORCEINLINE FWide3 RotateVectorByQuat(const FWide3& Vector, const FWideQuat& Q)
	{
		const FWide3 Qxyz = Q.Xyz();
		const FWide3 T = Cross(Qxyz, Vector) * FWide(2.f);
		return Vector + T * Q.W + Cross(Qxyz, T);
	}

	FORCEINLINE FWide3 UnrotateVectorByQuat(const FWide3& Vector, const FWideQuat& Q)
	{
		const FWide3 Qxyz = Q.Xyz();
		const FWide3 T = Cross(Qxyz, Vector) * FWide(2.f);
		return Vector - T * Q.W + Cross(Qxyz, T);
	}

	/** The shortest rotation taking unit vector A to unit vector B */
	FORCEINLINE FWideQuat FindQuatBetweenNormals(const FWide3& A, const FWide3& B)
	{
		const FWide W = FWide::One() + Dot(A, B);
		const FWideQuat Regular(Cross(A, B), W);
		// opposite vectors: any axis perpendicular to A
		const FWideQuat AxisXZ(-A.Z, FWide::Zero(), A.X, FWide::Zero());
		const FWideQuat AxisYZ(FWide::Zero(), -A.Z, A.Y, FWide::Zero());
		const FWideQuat Opposite = Select(Greater(Abs(A.X), Abs(A.Y)), AxisXZ, AxisYZ);
		return NormalizeQuat(Select(Greater(W, FWide(1e-6f)), Regular, Opposite));
	}

	// ---- the same on single values (per-strand set-up code)
	FORCEINLINE FQuat4f NormalizeQuat(const FQuat4f& Q)
	{
		const float SquaredNorm = Q.X * Q.X + Q.Y * Q.Y + Q.Z * Q.Z + Q.W * Q.W;
		if (SquaredNorm >= 1e-8f)
		{
			const float Inv = 1.f / FMath::Sqrt(SquaredNorm);
			return FQuat4f(Q.X * Inv, Q.Y * Inv, Q.Z * Inv, Q.W * Inv);
		}
		return FQuat4f(0.f, 0.f, 0.f, 1.f);
	}

	FORCEINLINE FQuat4f MultiplyQuat(const FQuat4f& A, const FQuat4f& B)
	{
		const FVector3f Axyz(A.X, A.Y, A.Z);
		const FVector3f Bxyz(B.X, B.Y, B.Z);
		const FVector3f Xyz = Bxyz * A.W + Axyz * B.W + FVector3f::CrossProduct(Axyz, Bxyz);
		return FQuat4f(Xyz.X, Xyz.Y, Xyz.Z, A.W * B.W - FVector3f::DotProduct(Axyz, Bxyz));
	}

	FORCEINLINE FQuat4f InverseQuat(const FQuat4f& Q) { return FQuat4f(-Q.X, -Q.Y, -Q.Z, Q.W); }

	FORCEINLINE FVector3f RotateVectorByQuat(const FVector3f& Vector, const FQuat4f& Q)
	{
		const FVector3f Qxyz(Q.X, Q.Y, Q.Z);
		const FVector3f T = 2.f * FVector3f::CrossProduct(Qxyz, Vector);
		return Vector + Q.W * T + FVector3f::CrossProduct(Qxyz, T);
	}

	FORCEINLINE FVector3f UnrotateVectorByQuat(const FVector3f& Vector, const FQuat4f& Q)
	{
		const FVector3f Qxyz(Q.X, Q.Y, Q.Z);
		const FVector3f T = 2.f * FVector3f::CrossProduct(Qxyz, Vector);
		return Vector - Q.W * T + FVector3f::CrossProduct(Qxyz, T);
	}

	FORCEINLINE FQuat4f FindQuatBetweenNormals(const FVector3f& A, const FVector3f& B)
	{
		const float W = 1.f + FVector3f::DotProduct(A, B);
		if (W > 1e-6f)
		{
			const FVector3f C = FVector3f::CrossProduct(A, B);
			return NormalizeQuat(FQuat4f(C.X, C.Y, C.Z, W));
		}
		return NormalizeQuat(FMath::Abs(A.X) > FMath::Abs(A.Y) ? FQuat4f(-A.Z, 0.f, A.X, 0.f) : FQuat4f(0.f, -A.Z, A.Y, 0.f));
	}

	/** The quaternion of a rotation whose rows are its axes (the engine's matrix convention) */
	inline FQuat4f QuatFromAxes(const FVector3f& AxisX, const FVector3f& AxisY, const FVector3f& AxisZ)
	{
		const float R[3][3] = { { AxisX.X, AxisX.Y, AxisX.Z }, { AxisY.X, AxisY.Y, AxisY.Z }, { AxisZ.X, AxisZ.Y, AxisZ.Z } };
		FQuat4f Q(0.f, 0.f, 0.f, 0.f);
		float Trace = R[0][0] + R[1][1] + R[2][2];
		if (Trace > 0.f)
		{
			const float InvS = 1.f / FMath::Sqrt(Trace + 1.f);
			const float S = 0.5f * InvS;
			Q.W = 0.5f * (1.f / InvS);
			Q.X = (R[1][2] - R[2][1]) * S;
			Q.Y = (R[2][0] - R[0][2]) * S;
			Q.Z = (R[0][1] - R[1][0]) * S;
		}
		else
		{
			int32 I = 0;
			if (R[1][1] > R[0][0])
			{
				I = 1;
			}
			if (R[2][2] > R[I][I])
			{
				I = 2;
			}
			const int32 J = (I + 1) % 3;
			const int32 K = (J + 1) % 3;
			Trace = R[I][I] - R[J][J] - R[K][K];
			const float InvS = 1.f / FMath::Sqrt(Trace + 1.f);
			const float S = 0.5f * InvS;
			float Components[3];
			Components[I] = 0.5f * (1.f / InvS);
			Components[J] = (R[I][J] + R[J][I]) * S;
			Components[K] = (R[I][K] + R[K][I]) * S;
			Q.W = (R[J][K] - R[K][J]) * S;
			Q.X = Components[0];
			Q.Y = Components[1];
			Q.Z = Components[2];
		}
		return NormalizeQuat(Q);
	}
}
