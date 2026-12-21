// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Components/SplineMeshComponent.h"
#include "LCCommon/LCBlueprintLibrary.h"

#include "BuildingAttachment.generated.h"

class AActor;

UENUM(BlueprintType)
enum class EAttachmentKind : uint8
{
	InstancedStaticMeshComponent UMETA(ToolTip = "Choose this if you need simple instanced static meshes for doors/windows (fastest)"),
	SplineMeshComponent UMETA(ToolTip = "Choose this if you need curved doors/windows (along the spline). Slower than ISM."),
	Actor UMETA(ToolTip = "Choose this to attach actor or blueprints to your buildings. Slower than ISM."),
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

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Attachment", meta=(ClampMin = "0", ClampMax = "1", DisplayPriority = "-1"))
	float Probability = 1;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Attachment", meta=(DisplayPriority = "0"))
	EAttachmentKind AttachmentKind = EAttachmentKind::InstancedStaticMeshComponent;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Attachment",
		meta=(EditConditionHides, EditCondition="AttachmentKind == EAttachmentKind::Actor", DisplayPriority = "1"))
	TSubclassOf<AActor> ActorClass;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Attachment",
		meta=(EditConditionHides, EditCondition="AttachmentKind != EAttachmentKind::Actor", DisplayPriority = "2", WeightedObjectClass="/Script/Engine.StaticMesh"))
	TArray<FWeightedObject> MeshSelection;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Attachment",
		meta=(DisplayPriority = "3", ToolTip = "Offset from the bottom/start of the wall segment: X is the tangent direction, Y is the inside direction, Z is the up direction"))
	FVector Offset = FVector(0, 0, 0);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Attachment",
		meta=(EditConditionHides, EditCondition="AttachmentKind != EAttachmentKind::SplineMeshComponent", DisplayPriority = "4"))
	FVector AxisOffsetMultiplier = FVector(0, 0, 0);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Attachment",
		meta=(EditConditionHides, EditCondition="AttachmentKind != EAttachmentKind::SplineMeshComponent", DisplayPriority = "5", ToolTip = "By default, the attachment is rotated alongside the tangent; use this to add an extra rotation"))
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

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Attachment",
		meta=(EditConditionHides, EditCondition="bFitToWallSegmentWidth", ClampMin = "0.01", DisplayPriority = "20"))
	double WidthScale = 1.0;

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
