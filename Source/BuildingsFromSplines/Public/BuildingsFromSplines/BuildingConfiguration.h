// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#pragma once

#include "Engine/StaticMesh.h"
#include "Engine/DataTable.h"
#include "Components/ActorComponent.h" 
#include "Components/SplineMeshComponent.h"

#include "ConcurrencyHelpers/LCReporter.h"
#include "BuildingsFromSplines/LogBuildingsFromSplines.h"
#include "BuildingsFromSplines/AssetLink.h"
#include "BuildingsFromSplines/BuildingInterior.h"
#include "LCCommon/LCBlueprintLibrary.h"
#include "LCCommon/ActorSelection.h"

#include "BuildingConfiguration.generated.h"

class UOSMUserData;

#define LOCTEXT_NAMESPACE "FBuildingsFromSplinesModule"

UENUM(BlueprintType)
enum class EBuildingGeometry : uint8
{
	/* Simple block without any geometry inside (best performance) */
	BuildingWithoutInside,

	/* Simple block with an empty inside */
	BuildingWithFloorsAndEmptyInside,
};

UENUM(BlueprintType)
enum class EAttachmentKind : uint8
{
	/* Choose this if you need simple instanced static meshes for doors/windows (fastest) */
	InstancedStaticMeshComponent,

	/* Choose this if you need curved doors/windows (along the spline). Slower than ISM. */
	SplineMeshComponent,

	/* Choose this to attach actor or blueprints to your buildings. Slower than ISM. */
	Actor,
};

UENUM(BlueprintType)
enum class EAxisKind : uint8
{
	Width, Thickness, Height
};

USTRUCT(BlueprintType)
struct FWeightedObject
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "WeightedConfig")
	TObjectPtr<UObject> Object;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "WeightedConfig")
	double Weight = 1;

	static TObjectPtr<UObject> GetRandomObject(const TArray<FWeightedObject>& Objects)
	{
		int Index = ULCBlueprintLibrary::GetRandomIndex<FWeightedObject>(Objects);
		if (0 <= Index && Index < Objects.Num()) return Objects[Index].Object;
		else return nullptr;
	}
};


USTRUCT(BlueprintType)
struct FAttachment
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Attachment", meta=(DisplayPriority = "-1"))
	// between 0 and 1
	float Probability = 1;
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Attachment", meta=(DisplayPriority = "0"))
	EAttachmentKind AttachmentKind = EAttachmentKind::InstancedStaticMeshComponent;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Attachment",
		meta=(EditConditionHides, EditCondition="AttachmentKind == EAttachmentKind::Actor", DisplayPriority = "1"))
	TSubclassOf<AActor> ActorClass;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Attachment",
		meta=(EditConditionHides, EditCondition="AttachmentKind != EAttachmentKind::Actor", DisplayPriority = "2", WeightedObjectClass="/Script/Engine.StaticMesh"))
	TArray<FWeightedObject> MeshSelection;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Attachment", meta=(DisplayPriority = "3"))
	/* offset from the bottom/start of the wall segment:
	 * X is the tangent direction, Y is the inside direction, Z is the up direction */
	FVector Offset = FVector(0, 0, 0);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Attachment",
		meta=(EditConditionHides, EditCondition="AttachmentKind != EAttachmentKind::SplineMeshComponent", DisplayPriority = "4"))
	FVector AxisOffsetMultiplier = FVector(0, 0, 0);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Attachment",
		meta=(EditConditionHides, EditCondition="AttachmentKind != EAttachmentKind::SplineMeshComponent", DisplayPriority = "5"))
	/* by default, the attachment is rotated alongside the tangent, you can use this variable
	 * to add an extra rotation to the attachment */
	FRotator ExtraRotation = FRotator::ZeroRotator;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Attachment",
		meta=(EditConditionHides, EditCondition="AttachmentKind == EAttachmentKind::SplineMeshComponent", DisplayPriority = "6"))
	TEnumAsByte<ESplineMeshAxis::Type> SplineMeshAxis = ESplineMeshAxis::X;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Attachment", meta=(DisplayPriority = "7"))
	bool bAddHoleZOffset = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Attachment", meta=(DisplayPriority = "8"))
	bool bAttachToExteriorFace = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Attachment", meta=(DisplayPriority = "20"))
	bool bFitToWallSegmentWidth = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Attachment", meta=(DisplayPriority = "21"))
	bool bFitToWallSegmentHeight = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Attachment", meta=(DisplayPriority = "22"))
	bool bFitToHoleHeight = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Attachment", meta=(DisplayPriority = "23"))
	bool bFitToWallSegmentThickness = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Attachment",
		meta=(EditConditionHides, EditCondition="!bFitToWallSegmentWidth", DisplayPriority = "24")
	)
	double OverrideWidth = 0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Attachment",
		meta=(EditConditionHides, EditCondition="!bFitToWallSegmentHeight && !bFitToHoleHeight", DisplayPriority = "25")
	)
	double OverrideHeight = 0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Attachment",
		meta=(EditConditionHides, EditCondition="!bFitToWallSegmentThickness", DisplayPriority = "26")
	)
	double OverrideThickness = 0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Attachment",
		meta=(EditConditionHides, EditCondition="AttachmentKind != EAttachmentKind::SplineMeshComponent", DisplayPriority = "100")
	)
	EAxisKind XAxis = EAxisKind::Width;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Attachment",
		meta=(EditConditionHides, EditCondition="AttachmentKind != EAttachmentKind::SplineMeshComponent", DisplayPriority = "101")
	)
	EAxisKind YAxis = EAxisKind::Thickness;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Attachment",
		meta=(EditConditionHides, EditCondition="AttachmentKind != EAttachmentKind::SplineMeshComponent", DisplayPriority = "102")
	)
	EAxisKind ZAxis = EAxisKind::Height;
};

UENUM(BlueprintType)
enum class EWallSegmentKind : uint8
{
	Wall,
	Hole
};

UCLASS(BlueprintType, Blueprintable, EditInlineNew, DefaultToInstanced)
class BUILDINGSFROMSPLINES_API UWallSegment : public UObject
{
	GENERATED_BODY()

public:
	UPROPERTY()
	bool bLinkedToAsset = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "WallSegment", meta = (DisplayPriority = "-1"))
	EWallSegmentKind WallSegmentKind = EWallSegmentKind::Wall;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "WallSegment", meta = (DisplayPriority = "0"))
	bool bAutoExpand = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "WallSegment", meta = (DisplayPriority = "1"))
	double SegmentLength = 100;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "WallSegment",
		meta = (EditCondition = "WallSegmentKind == EWallSegmentKind::Hole", EditConditionHides, DisplayPriority = "1")
	)
	double HoleDistanceToFloor = 100;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "WallSegment",
		meta = (EditCondition = "WallSegmentKind == EWallSegmentKind::Hole", EditConditionHides, DisplayPriority = "1")
	)
	double HoleHeight = 100;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, AdvancedDisplay, Category = "WallSegment",
		meta = (EditCondition = "WallSegmentKind == EWallSegmentKind::Hole", EditConditionHides, DisplayPriority = "1")
	)
	FString UnderHoleInteriorMaterialExpr;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, AdvancedDisplay, Category = "WallSegment",
		meta = (EditCondition = "WallSegmentKind == EWallSegmentKind::Hole", EditConditionHides, DisplayPriority = "2")
	)
	FString OverHoleInteriorMaterialExpr;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, AdvancedDisplay, Category = "WallSegment",
		meta = (EditCondition = "WallSegmentKind == EWallSegmentKind::Hole", EditConditionHides, DisplayPriority = "3")
	)
	FString UnderHoleExteriorMaterialExpr;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, AdvancedDisplay, Category = "WallSegment",
		meta = (EditCondition = "WallSegmentKind == EWallSegmentKind::Hole", EditConditionHides, DisplayPriority = "4")
	)
	FString OverHoleExteriorMaterialExpr;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, AdvancedDisplay, Category = "WallSegment",
		meta = (EditCondition = "WallSegmentKind != EWallSegmentKind::Hole", EditConditionHides, DisplayPriority = "1")
	)
	FString InteriorWallMaterialExpr;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, AdvancedDisplay, Category = "WallSegment",
		meta = (EditCondition = "WallSegmentKind != EWallSegmentKind::Hole", EditConditionHides, DisplayPriority = "2")
	)
	FString ExteriorWallMaterialExpr;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, AdvancedDisplay, Category = "WallSegment", meta = (DisplayPriority = "10"))
	bool bOverrideWallThickness = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, AdvancedDisplay, Category = "WallSegment",
		meta = (EditCondition = "bOverrideWallThickness", EditConditionHides, DisplayPriority = "11")
	)
	double InternalWallThickness = 0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, AdvancedDisplay, Category = "WallSegment",
		meta = (EditCondition = "bOverrideWallThickness", EditConditionHides, DisplayPriority = "12")
	)
	double ExternalWallThickness = 0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "WallSegment", meta = (DisplayPriority = "100"))
	TArray<FAttachment> Attachments;

	FString ToString() const
	{
		FString Result;
		Result += "WallSegmentKind: ";
		Result += UEnum::GetValueAsString(WallSegmentKind);
		Result += ", SegmentLength: ";
		Result += FString::SanitizeFloat(SegmentLength);
		Result += ", HoleDistanceToFloor: ";
		Result += FString::SanitizeFloat(HoleDistanceToFloor);
		Result += ", HoleHeight: ";
		Result += FString::SanitizeFloat(HoleHeight);
		Result += ", Attachments: ";
		Result += FString::FromInt(Attachments.Num());
		return Result;
	}
};

USTRUCT(BlueprintType)
struct FWallOpening
{
	GENERATED_BODY()

	/* Key in WallSegmentsMap for a hole (window, doors, attachments, etc) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Opening")
	FString SegmentKey;

	/* Distance from the start of the perimeter to the start of the opening */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Opening")
	double Position = 0;
};

UCLASS(BlueprintType, Blueprintable, EditInlineNew, DefaultToInstanced)
class BUILDINGSFROMSPLINES_API ULevelDescription : public UObject
{
	GENERATED_BODY()

public:
	UPROPERTY()
	bool bLinkedToAsset = true;

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "LevelDescription",
		meta = (DisplayPriority = "1")
	)
	double LevelHeight = 300;

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "LevelDescription",
		meta = (DisplayPriority = "2")
	)
	double FloorThickness = 20;

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "LevelDescription",
		meta = (DisplayPriority = "10")
	)
	FString FloorMaterialExpr;

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "LevelDescription",
		meta = (DisplayPriority = "11")
	)
	/* Ceiling Material Index for the floor below this one */
	FString UnderFloorMaterialExpr;
	
	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "LevelDescription",
		meta = (DisplayPriority = "12")
	)
	/**
	 * if checked, the wall segments correspond to the space between two corners
	 * if unchecked, the wall segments correspond to the whole level, all around the building 
	 */
	bool bResetWallSegmentsOnCorners = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LevelDescription", meta = (DisplayPriority = "100"))
	TMap<FString, TObjectPtr<UWallSegment>> WallSegmentsMap;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LevelDescription", meta = (DisplayPriority = "101"))
	FString WallSegmentsExpression;

	/* If not empty, WallSegmentsExpression is ignored and wall segments are not reset on corners */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LevelDescription", meta = (DisplayPriority = "102"))
	TArray<FWallOpening> Openings;

	/* Key in WallSegmentsMap used to fill the gaps between openings (resized to fit) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LevelDescription", meta = (DisplayPriority = "103"))
	FString FillerKey;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LevelDescription", meta = (DisplayPriority = "104"))
	TArray<FRoomRequirement> InteriorRooms;

	bool ResetsOnCorners() const { return bResetWallSegmentsOnCorners && Openings.IsEmpty(); }

	UWallSegment* GetSegment(const FString& Key) const;

	bool HasSegment(const FString& Key) const { return HasKeyInMap(WallSegmentsMap, Key); }

	bool RequireSegment(const FString& Key, const FString& LevelKey) const;
};

UENUM(BlueprintType)
enum class ERoofKind : uint8
{
	None,
	Flat,
	Point,
	InnerSpline,
	Hip,
	Gable
};

// this doesn't need to be UActorComponent, but changing back to UObject will make old maps crash on load
UCLASS(PrioritizeCategories = "Building", BlueprintType, Blueprintable, EditInlineNew)
class BUILDINGSFROMSPLINES_API UBuildingConfiguration : public UActorComponent
{
	GENERATED_BODY()

public:
	UPROPERTY()
	bool bLinkedToAsset = true;

	UBuildingConfiguration();

	virtual EBuildingGeometry GetBuildingGeometry() const { return BuildingGeometry; }
	virtual bool HasAutoStairs() const { return bAutoStairs; }

	/** Structural Settings */

	/* Choose whether you want geometry inside your building, and holes for windows  */
	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Building|Structure",
		meta = (DisplayPriority = "-5")
	)
	EBuildingGeometry BuildingGeometry = EBuildingGeometry::BuildingWithoutInside;

	/* The thickness of the external walls */
	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Building|Structure",
		meta = (EditCondition = "BuildingGeometry == EBuildingGeometry::BuildingWithFloorsAndEmptyInside", EditConditionHides, DisplayPriority = "0")
	)
	double ExternalWallThickness = 10;
	
	/* The thickness of the internal walls */
	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Building|Structure",
		meta = (EditCondition = "BuildingGeometry == EBuildingGeometry::BuildingWithFloorsAndEmptyInside", EditConditionHides, DisplayPriority = "1")
	)
	double InternalWallThickness = 1;

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Building|Structure",
		meta = (EditCondition = "BuildingGeometry == EBuildingGeometry::BuildingWithFloorsAndEmptyInside", EditConditionHides, DisplayPriority = "2")
	)
	bool bKeepWallsInsideSpline = false;

	/* Build floor tiles. */
	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Building|Structure",
		meta = (EditCondition = "BuildingGeometry == EBuildingGeometry::BuildingWithFloorsAndEmptyInside", EditConditionHides, DisplayPriority = "4")
	)
	bool bBuildFloorTiles = true;

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Building|Structure",
		meta = (EditCondition = "BuildingGeometry == EBuildingGeometry::BuildingWithFloorsAndEmptyInside && bBuildFloorTiles", EditConditionHides, DisplayPriority = "5")
	)
	bool bBuildCeilingUnderPitchedRoof = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Stairs")
	bool bAutoStairs = false;

	// Width of the stairs
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Stairs", meta = (EditCondition = "bAutoStairs"))
	double StairsWidth = 100;

	// Maximum height of one step; the number of steps is derived from the level height
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Stairs", meta = (EditCondition = "bAutoStairs"))
	double StairsMaxRiser = 18;

	// Depth of one step
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Stairs", meta = (EditCondition = "bAutoStairs"))
	double StairsTreadDepth = 27;

	// Material expression of the stairs; if empty, the stairs use the floor material of the level they start from
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Stairs", meta = (EditCondition = "bAutoStairs"))
	FString StairsMaterialExpr;

	// Minimum headroom above the stairs; the floor above a flight is cut away where there is less
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Stairs", meta = (EditCondition = "bAutoStairs"))
	double StairsHeadroom = 200;

	// Free space between the wall and the side of the stairs when they are first placed
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Stairs", meta = (EditCondition = "bAutoStairs"))
	double StairsWallGap = 50;

	// Free floor in front of the first step, measured from the corner when the stairs are first placed
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Stairs", meta = (EditCondition = "bAutoStairs"))
	double StairsEntryClearance = 120;
		
	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Building|Structure",
		meta = (DisplayPriority = "15")
	)
	/**
	  * If true (this takes precedence over NumFloors or UseRandomNumFloors) and if the Asset User Data
	  * contains a levels value, the number of floors is set to this value.
	  * If it contains a height value, the number of floors is set to the height in meters divided by 3 meters. */
	bool bAutoComputeNumFloors = true;

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Building|Structure",
		meta = (EditCondition = "bAutoComputeNumFloors", EditConditionHides, DisplayPriority = "16")
	)
	FString LevelsTag = "building_levels";

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Building|Structure",
		meta = (EditCondition = "bAutoComputeNumFloors", EditConditionHides, DisplayPriority = "17")
	)
	FString HeightTag = "height";

	/* Random number of floors */
	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Building|Structure",
		meta = (DisplayPriority = "20")
	)
	bool bUseRandomNumFloors = false;
	
	/* The number of floors (including ground level) */
	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Building|Structure",
		meta = (EditCondition = "!bUseRandomNumFloors", EditConditionHides, DisplayPriority = "21")
	)
	int NumFloors = 5;
	
	/* Minimum number of floors */
	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Building|Structure",
		meta = (EditCondition = "bUseRandomNumFloors", EditConditionHides, DisplayPriority = "22")
	)
	int MinNumFloors = 4;
	
	/* Maximum number of floors */
	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Building|Structure",
		meta = (EditCondition = "bUseRandomNumFloors", EditConditionHides, DisplayPriority = "23")
	)
	int MaxNumFloors = 8;

	/* The number of subdivisions in a wall (increase it if you want round buildings) */
	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Building|Structure",
		meta = (DisplayPriority = "100")
	)
	int WallSubdivisions = 0;

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Building|Structure",
		meta = (DisplayPriority = "102")
	)
	/**
	 * If true, then the next time the Building is generated, ExtraWallBottom is set to the difference
	 * between the maximum and minimum Z coordinates of the splines points, to which we add PadBottom.
	 */
	bool bAutoPadWallBottom = true;
	
	/* Wall height below the first floor */
	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Building|Structure",
		meta = (EditCondition = "!bAutoPadWallBottom", EditConditionHides, DisplayPriority = "103")
	)
	int ExtraWallBottom = 0;
	
	/* Wall height below the first floor */
	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Building|Structure",
		meta = (EditCondition = "bAutoPadWallBottom", EditConditionHides, DisplayPriority = "103")
	)
	int PadBottom = 0;
	
	/* Wall height above the last floor */
	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Building|Structure",
		meta = (DisplayPriority = "104")
	)
	int ExtraWallTop = 20;

	/* Compute UVs using box projection for floors */
	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Building|Structure",
		meta = (DisplayPriority = "1002")
	)
	bool bAutoGenerateUVsFloors = true;

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Building|Structure",
		meta = (DisplayPriority = "1004")
	)
	bool bEnableComplexCollision = false;

	
	/** Materials */

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Building|Materials",
		meta = (DisplayPriority = "0")
	)
	TMap<FString, TObjectPtr<UMaterialInterface>> Materials;

	int ResolveMaterial(FString ExprStr) const;
	void GetMaterialsArray(TArray<TObjectPtr<UMaterialInterface>>& Out) const;

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Building|Materials",
		meta = (EditCondition = "BuildingGeometry == EBuildingGeometry::BuildingWithFloorsAndEmptyInside", EditConditionHides, DisplayPriority = "0")
	)
	FString InteriorMaterialExpr;

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Building|Materials",
		meta = (DisplayPriority = "1")
	)
	FString ExteriorMaterialExpr;

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Building|Materials",
		meta = (DisplayPriority = "2")
	)
	FString ExtraWallBottomMaterialExpr;

	/** Levels */

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Building|Levels", meta = (DisplayPriority = "0"))
	/**
	  * if false, then the same level can be generated in different ways due to randomization in the wall segments
	  * if true, then all occurrences of a given level in the building will be identical, and the same wall makes the same random
	  * choices in every level: levels with the same choices keep their openings aligned
	  */
	bool bCacheLevelsWithinBuilding = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Building|Levels", meta = (DisplayPriority = "1", ShowInnerProperties))
	TMap<FString, TObjectPtr<ULevelDescription>> LevelsMap;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Building|Levels", meta = (DisplayPriority = "2"))
	// an expression using the level names above, with space for concatenation, star (*) for repetition {A:2, B:3, C:5} for random choice
	FString LevelsExpression = "GroundLevel OtherLevel*";

	bool HasInteriorObjects() const
	{
		for (const auto& Pair : LevelsMap)
		{
			const ULevelDescription* Level = AssetLink::Resolve(Pair.Value.Get());
			if (!IsValid(Level)) continue;
			for (const FRoomRequirement& Room : Level->InteriorRooms)
			{
				const UInteriorPreset* Preset = Room.GetPreset();
				if (IsValid(Preset) && Room.MaxCount != 0 && !Preset->InteriorObjects.IsEmpty()) return true;
			}
		}
		return false;
	}

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Building|Interior", meta = (DisplayPriority = "2", ClampMin = "0"))
	int32 InteriorCullDistance = 4000;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Building|Interior", meta = (DisplayPriority = "2", ClampMin = "0"))
	int32 InteriorSpawnDistance = 8000;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Building|Interior", meta = (DisplayPriority = "2", ClampMin = "0"))
	int32 InteriorDespawnDistance = 12000;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Building|Interior", meta = (DisplayPriority = "3"))
	bool bInteriorCastShadow = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, AdvancedDisplay, Category = "Building|Interior", meta = (ClampMin = "0"))
	double DoorKeepoutHalfDepth = 110.0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, AdvancedDisplay, Category = "Building|Interior", meta = (ClampMin = "0"))
	double DoorKeepoutSideMargin = 40.0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, AdvancedDisplay, Category = "Building|Interior", meta = (ClampMin = "0"))
	double WindowKeepoutMargin = 25.0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, AdvancedDisplay, Category = "Building|Interior", meta = (ClampMin = "0"))
	double StairKeepoutSideMargin = 35.0;

	ULevelDescription* GetLevel(const FString& Key) const;
	bool HasLevel(const FString& Key) const { return HasKeyInMap(LevelsMap, Key); }
	bool RequireLevel(const FString& Key) const;

	/** Roof Settings */

	/* Build roof */
	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Building|Roof",
		meta = (DisplayPriority = "1")
	)
	ERoofKind RoofKind = ERoofKind::Flat;

	/* The length of the roof that goes outside the building (overhang) */
	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Building|Roof",
		meta = (
			EditCondition = "RoofKind != ERoofKind::None && RoofKind != ERoofKind::Flat",
			EditConditionHides, DisplayPriority = "3"
		)
	)
	double OuterRoofDistance = 100;
	
	/* The distance from the walls to the inner/top part of the roof */
	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Building|Roof",
		meta = (
			EditCondition = "RoofKind == ERoofKind::InnerSpline",
			EditConditionHides, DisplayPriority = "4"
		)
	)
	double InnerRoofDistance = 50;
	
	/* Roof thickness */
	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Building|Roof",
		meta = (
			EditCondition = "RoofKind != ERoofKind::None && RoofKind != ERoofKind::Flat",
			EditConditionHides, DisplayPriority = "5"
		)
	)
	double RoofThickness = 5;
	
	/* The distance from the top of the walls to the top of the roof */
	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Building|Roof",
		meta = (
			EditCondition = "RoofKind == ERoofKind::Point || RoofKind == ERoofKind::InnerSpline",
			EditConditionHides, DisplayPriority = "6"
		)
	)
	double RoofHeight = 250;
	
	/* The angle of roof faces in °, 0° means fully horizontal, and 90° fully vertical */
	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Building|Roof",
		meta = (
			EditCondition = "RoofKind == ERoofKind::Hip || RoofKind == ERoofKind::Gable",
			EditConditionHides, DisplayPriority = "6"
		)
	)
	double RoofAngle = 30;

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Building|Roof",
		meta = (EditCondition = "RoofKind != ERoofKind::None", EditConditionHides, DisplayPriority = "100")
	)
	FString RoofMaterialExpr;

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Building|Roof",
		meta = (EditCondition = "BuildingGeometry == EBuildingGeometry::BuildingWithFloorsAndEmptyInside && RoofKind != ERoofKind::None", EditConditionHides, DisplayPriority = "101")
	)
	FString UnderRoofMaterialExpr;

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Building|Roof",
		meta = (EditCondition = "RoofKind == ERoofKind::Gable", EditConditionHides, DisplayPriority = "101")
	)
	FString GableMaterialExpr;

	
	/** Push out of collision */
	
	/* Will attempt to push the building in 8 horizontal directions for a number of steps to prevent collisions. */
	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Building|PushOutOfCollision",
		meta = (DisplayPriority = "0")
	)
	bool bAttemptToPushOutOfCollision = true;

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Building|PushOutOfCollision",
		meta = (EditCondition = "bAttemptToPushOutOfCollision", EditConditionHides, DisplayPriority = "1")
	)
	int PushMaxSteps = 10;

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Building|PushOutOfCollision",
		meta = (EditCondition = "bAttemptToPushOutOfCollision", EditConditionHides, DisplayPriority = "2")
	)
	int PushStepSize = 200;

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Building|PushOutOfCollision",
		meta = (EditCondition = "bAttemptToPushOutOfCollision", EditConditionHides, DisplayPriority = "3")
	)
	FName PusherTag = "can-push-buildings";

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Building|PushOutOfCollision",
		meta = (EditCondition = "bAttemptToPushOutOfCollision", EditConditionHides, DisplayPriority = "4")
	)
	bool bShowPushDebug = false;

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Building|PushOutOfCollision",
		meta = (EditCondition = "bAttemptToPushOutOfCollision", EditConditionHides, DisplayPriority = "5")
	)
	bool bReprojectSplineOnLandscapeAfterPush = false;

	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Building|PushOutOfCollision",
		meta = (EditCondition = "bAttemptToPushOutOfCollision && bReprojectSplineOnLandscapeAfterPush", EditConditionHides, DisplayPriority = "6")
	)
	FActorSelection ReprojectionActorSelection;

	
	/** Conversions to Static Mesh or Volume */
	
	/* Convert to static mesh after the building is generated. */
	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Building|Conversions",
		meta = (DisplayPriority = "0")
	)
	bool bConvertToStaticMesh = false;

	/* Enable Nanite when converting building to static mesh. */
	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Building|Conversions",
		meta = (EditCondition = "bConvertToStaticMesh", EditConditionHides, DisplayPriority = "1")
	)
	bool bEnableNanite = true;

	/* Whether the generated building can receive decals. */
	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Building|Conversions",
		meta = (EditCondition = "bConvertToStaticMesh", EditConditionHides, DisplayPriority = "2")
	)
	bool bBuildingReceiveDecals = false;

	/* Convert to volume after the building is generated. */
	UPROPERTY(
		EditAnywhere, BlueprintReadWrite, Category = "Building|Conversions",
		meta = (DisplayPriority = "3")
	)
	bool bConvertToVolume = false;


	bool AutoComputeNumFloors(UOSMUserData *BuildingOSMUserData, int& OutNumFloors) const;

};

#undef LOCTEXT_NAMESPACE