// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "LCCommon/LCDynamicMeshComponent.h"

#include "Misc/EngineVersionComparison.h"
#include "Misc/Guid.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(LCDynamicMeshComponent)

ULCDynamicMeshComponent::ULCDynamicMeshComponent()
{
#if !UE_VERSION_OLDER_THAN(5, 5, 0)
	SetMeshDrawPath(EDynamicMeshDrawPath::StaticDraw);
#endif
}

void ULCDynamicMeshComponent::CookCollisionAsync(FOnAsyncPhysicsCookFinished OnFinished)
{
	check(IsInGameThread());
	for (UBodySetup* OldBody : AsyncBodySetupQueue)
	{
		if (OldBody) OldBody->AbortPhysicsMeshAsyncCreation();
	}

	UBodySetup* BodySetup = CreateBodySetupHelper();
	if (!BodySetup)
	{
		OnFinished.ExecuteIfBound(false);
		return;
	}

	AsyncBodySetupQueue.Add(BodySetup);
	BodySetup->CollisionTraceFlag = CollisionType;
	BodySetup->RemoveSimpleCollision();
	BodySetup->AddCollisionFrom(AggGeom);

	TWeakObjectPtr<ULCDynamicMeshComponent> WeakComp(this);
	BodySetup->CreatePhysicsMeshesAsync(FOnAsyncPhysicsCookFinished::CreateLambda(
		[WeakComp, BodySetup, OnFinished = MoveTemp(OnFinished)](bool bSuccess)
		{
			bool bInstalled = false;
			if (ULCDynamicMeshComponent* Comp = WeakComp.Get())
			{
				Comp->FinishPhysicsAsyncCook(bSuccess, BodySetup);
				Comp->bCollisionUpdatePending = false;
				bInstalled = (Comp->GetBodySetup() == BodySetup);
			}
			OnFinished.ExecuteIfBound(bInstalled);
		}));
}

void ULCDynamicMeshComponent::GetMeshId(FString& OutMeshId)
{
	OutMeshId = FGuid::NewGuid().ToString(EGuidFormats::Digits);
}

bool ULCDynamicMeshComponent::GetTriMeshSizeEstimates(FTriMeshCollisionDataEstimates& OutTriMeshEstimates, bool bInUseAllTriData) const
{
	return false;
}
