// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

#include "LCTile.generated.h"

USTRUCT(BlueprintType)
struct LCCOMMON_API FTile
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Tile")
	int Zoom;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Tile")
	int X;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Tile")
	int Y;

	FTile()
		: Zoom(0)
		, X(0)
		, Y(0)
	{}

	FTile(int InZoom, int InX, int InY)
		: Zoom(InZoom)
		, X(InX)
		, Y(InY)
	{}

	bool operator==(const FTile& Other) const
	{
		return Zoom == Other.Zoom && X == Other.X && Y == Other.Y;
	}

	static int NumRows(int Zoom, bool bGeodetic)
	{
		return bGeodetic ? FMath::Max(1, (1 << Zoom) / 2) : 1 << Zoom;
	}

	static double FractionY(double Latitude, bool bGeodetic)
	{
		return bGeodetic ? (90.0 - Latitude) / 180.0 : (1.0 - asinh(FMath::Tan(FMath::DegreesToRadians(Latitude))) / UE_PI) / 2.0;
	}

	static FTile At(int Zoom, double Longitude, double Latitude, bool bGeodetic)
	{
		const int Columns = 1 << Zoom;
		const int Rows = NumRows(Zoom, bGeodetic);
		const int Column = FMath::FloorToInt((Longitude + 180.0) / 360.0 * Columns);
		return FTile(Zoom, (Column % Columns + Columns) % Columns, FMath::Clamp(FMath::FloorToInt(FractionY(Latitude, bGeodetic) * Rows), 0, Rows - 1));
	}

	static double Longitude(int Zoom, double X)
	{
		return X / (1 << Zoom) * 360.0 - 180;
	}

	static double Latitude(int Zoom, double Y, bool bGeodetic)
	{
		const double N = 1 << Zoom;
		return bGeodetic ? 90.0 - Y / N * 360.0 : FMath::RadiansToDegrees(FMath::Atan(FMath::Sinh(UE_PI * (1 - 2 * Y / N))));
	}

	static FVector4d Bounds(int Zoom, int MinX, int MaxX, int MinY, int MaxY, bool bGeodetic)
	{
		return FVector4d(Longitude(Zoom, MinX), Longitude(Zoom, MaxX + 1), Latitude(Zoom, MaxY + 1, bGeodetic), Latitude(Zoom, MinY, bGeodetic));
	}

	friend uint32 GetTypeHash(const FTile& Other)
	{
		uint32 Hash = 0;
		Hash = FCrc::MemCrc32(&Other.Zoom, sizeof(int));
		Hash = FCrc::MemCrc32(&Other.X, sizeof(int), Hash);
		Hash = FCrc::MemCrc32(&Other.Y, sizeof(int), Hash);
		return Hash;
	}
};
