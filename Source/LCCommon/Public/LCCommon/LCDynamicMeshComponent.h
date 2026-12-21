// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#pragma once

#include "Components/DynamicMeshComponent.h"
#include "PhysicsEngine/BodySetup.h"

#include "LCDynamicMeshComponent.generated.h"

UCLASS(ClassGroup = Rendering, meta = (BlueprintSpawnableComponent))
class LCCOMMON_API ULCDynamicMeshComponent : public UDynamicMeshComponent
{
	GENERATED_BODY()

public:
	ULCDynamicMeshComponent();

	void CookCollisionAsync(FOnAsyncPhysicsCookFinished OnFinished);

	virtual void GetMeshId(FString& OutMeshId) override;
	virtual bool GetTriMeshSizeEstimates(struct FTriMeshCollisionDataEstimates& OutTriMeshEstimates, bool bInUseAllTriData) const override;
};
