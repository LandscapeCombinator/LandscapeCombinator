// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "GameFramework/DefaultPawn.h"
#include "LCPawn.generated.h"

class ALevelCoordinates;
class UGlobalCoordinates;
class UEnhancedInputComponent;
class UFloatingPawnMovement;
class UInputAction;
class UInputMappingContext;
struct FInputActionValue;

UCLASS(Config = Game)
class COORDINATES_API ALCPawn : public ADefaultPawn
{
	GENERATED_BODY()

public:
	ALCPawn(const FObjectInitializer& ObjectInitializer);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Navigation")
	bool bSphereNavigation = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Config, Category = "Navigation")
	bool bAzerty = false;

	static constexpr double SpeedStep = 1.4;

	UFUNCTION(BlueprintCallable, Category = "Navigation")
	void SetSpeedScale(double Scale);

	UFUNCTION(BlueprintPure, Category = "Navigation")
	double GetSpeedScale() const;

	virtual void Tick(float DeltaTime) override;
	virtual void MoveUp_World(float Value) override;

protected:
	virtual void BeginPlay() override;
	virtual void PossessedBy(AController* NewController) override;
	virtual void UnPossessed() override;
	virtual void SetupPlayerInputComponent(class UInputComponent* PlayerInputComponent) override;
	virtual void SetupInputMappings(UEnhancedInputComponent& Input, UInputMappingContext& Context);

	UInputAction* MakeAxis(UEnhancedInputComponent& Input, TFunction<void(float)> Handler);

private:
	UPROPERTY(Transient)
	TObjectPtr<UInputMappingContext> MappingContext;

	TWeakObjectPtr<ALevelCoordinates> LevelCoordinates;
	FVector LastLocation = FVector::ZeroVector;
	FRotator LastRotation = FRotator::ZeroRotator;
	bool bHasLast = false;

	UGlobalCoordinates* GetSphereCoordinates() const;
	ALevelCoordinates* FindNearestSphereBody() const;
	const UFloatingPawnMovement* GetDefaultMovement() const;
	void HandleAxis(const FInputActionValue& Value, TFunction<void(float)> Handler);
	void HandleLook(const FInputActionValue& Value);
};
