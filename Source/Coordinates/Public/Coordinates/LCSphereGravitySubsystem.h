// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"

#include "LCSphereGravitySubsystem.generated.h"

class FLCSphereGravityCallback;

UCLASS()
class COORDINATES_API ULCSphereGravitySubsystem : public UTickableWorldSubsystem
{
	GENERATED_BODY()

public:
	virtual void OnWorldBeginPlay(UWorld& InWorld) override;
	virtual void Deinitialize() override;
	virtual void Tick(float DeltaTime) override;
	virtual TStatId GetStatId() const override;

protected:
	virtual bool DoesSupportWorldType(const EWorldType::Type WorldType) const override;

private:
	void PushInput(UWorld& World, bool bForce);

	FLCSphereGravityCallback* Callback = nullptr;
	TArray<FVector4> CurrentSpheres;
	TArray<FVector4> LastSpheres;
	double LastGravityZ = 0;
	int32 GravityGroupIndex = 1;
};
