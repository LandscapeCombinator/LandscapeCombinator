// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "Coordinates/LCPawn.h"
#include "Coordinates/LevelCoordinates.h"
#include "Coordinates/BodyNavigation.h"
#include "Coordinates/GlobalCoordinates.h"

#include "Camera/PlayerCameraManager.h"
#include "Components/InputComponent.h"
#include "GameFramework/FloatingPawnMovement.h"
#include "GameFramework/PlayerController.h"
#include "InputCoreTypes.h"
#include "Kismet/GameplayStatics.h"
#include "Engine/LocalPlayer.h"
#include "EnhancedInputComponent.h"
#include "EnhancedInputSubsystems.h"
#include "InputAction.h"
#include "InputMappingContext.h"
#include "InputModifiers.h"

#if PLATFORM_WINDOWS
#include "Windows/WindowsHWrapper.h"
#endif

namespace
{
	bool IsAzertyLayout()
	{
#if PLATFORM_WINDOWS
		constexpr UINT QwertyQScanCode = 0x10;
		return MapVirtualKeyExW(QwertyQScanCode, MAPVK_VSC_TO_VK, GetKeyboardLayout(0)) == 'A';
#else
		const FString Locale = FPlatformMisc::GetDefaultLocale().Replace(TEXT("_"), TEXT("-"));
		return Locale.StartsWith(TEXT("fr-FR")) || Locale.StartsWith(TEXT("fr-BE")) || Locale.StartsWith(TEXT("nl-BE"));
#endif
	}
}

ALCPawn::ALCPawn(const FObjectInitializer& ObjectInitializer) : Super(ObjectInitializer)
{
	bAddDefaultMovementBindings = false;

	bAzerty = IsAzertyLayout();

	if (UFloatingPawnMovement* Movement = Cast<UFloatingPawnMovement>(GetMovementComponent()))
	{
		Movement->MaxSpeed = 1500;
		Movement->Acceleration = 1e12f;
		Movement->Deceleration = 1e12f;
	}
}

void ALCPawn::BeginPlay()
{
	Super::BeginPlay();
	LevelCoordinates = Cast<ALevelCoordinates>(UGameplayStatics::GetActorOfClass(this, ALevelCoordinates::StaticClass()));
}

void ALCPawn::PossessedBy(AController* NewController)
{
	Super::PossessedBy(NewController);
	bHasLast = false;

	APlayerController* PC = Cast<APlayerController>(NewController);
	if (PC && PC->PlayerCameraManager)
	{
		PC->PlayerCameraManager->ViewRollMin = -179.9f;
		PC->PlayerCameraManager->ViewRollMax = 179.9f;
	}
}

void ALCPawn::UnPossessed()
{
	const APlayerController* PC = Cast<APlayerController>(GetController());
	UEnhancedInputLocalPlayerSubsystem* Subsystem = PC ? ULocalPlayer::GetSubsystem<UEnhancedInputLocalPlayerSubsystem>(PC->GetLocalPlayer()) : nullptr;
	if (Subsystem && MappingContext) Subsystem->RemoveMappingContext(MappingContext);
	MappingContext = nullptr;

	Super::UnPossessed();
}

UGlobalCoordinates* ALCPawn::GetSphereCoordinates() const
{
	const ALevelCoordinates* LC = LevelCoordinates.Get();
	if (!bSphereNavigation || !IsValid(LC) || !IsValid(LC->GlobalCoordinates) || !LC->GlobalCoordinates->IsSphere()) return nullptr;
	return LC->GlobalCoordinates;
}

ALevelCoordinates* ALCPawn::FindNearestSphereBody() const
{
	ALevelCoordinates* Nearest = ALevelCoordinates::FindNearestSphereBody(GetWorld(), GetActorLocation());
	return Nearest ? Nearest : LevelCoordinates.Get();
}

void ALCPawn::Tick(float DeltaTime)
{
	Super::Tick(DeltaTime);

	if (!bSphereNavigation || !IsValid(Controller))
	{
		bHasLast = false;
		return;
	}

	ALevelCoordinates* Nearest = FindNearestSphereBody();
	if (Nearest != LevelCoordinates.Get())
	{
		LevelCoordinates = Nearest;
		bHasLast = false;
	}

	const UGlobalCoordinates* Coordinates = GetSphereCoordinates();
	if (!IsValid(Coordinates))
	{
		bHasLast = false;
		return;
	}

	FVector Location = GetActorLocation();
	FRotator Rotation = Controller->GetControlRotation();
	FBodyNavigation::Apply(*Coordinates, bHasLast ? &LastLocation : nullptr, bHasLast ? &LastRotation : nullptr, Location, Rotation);
	SetActorLocation(Location);
	Controller->SetControlRotation(Rotation);

	LastLocation = GetActorLocation();
	LastRotation = Controller->GetControlRotation();
	bHasLast = true;
}

void ALCPawn::MoveUp_World(float Value)
{
	const UGlobalCoordinates* Coordinates = GetSphereCoordinates();
	const FVector Up = Coordinates ? Coordinates->Up(GetActorLocation()) : FVector::UpVector;
	if (Value != 0.f) AddMovementInput(Up, Value);
}

void ALCPawn::SetupPlayerInputComponent(UInputComponent* PlayerInputComponent)
{
	Super::SetupPlayerInputComponent(PlayerInputComponent);

	UEnhancedInputComponent* Input = Cast<UEnhancedInputComponent>(PlayerInputComponent);
	const APlayerController* PC = Cast<APlayerController>(GetController());
	if (!Input || !PC) return;

	MappingContext = NewObject<UInputMappingContext>(this);
	SetupInputMappings(*Input, *MappingContext);
	ULocalPlayer::GetSubsystem<UEnhancedInputLocalPlayerSubsystem>(PC->GetLocalPlayer())->AddMappingContext(MappingContext, -1000);
}

UInputAction* ALCPawn::MakeAxis(UEnhancedInputComponent& Input, TFunction<void(float)> Handler)
{
	UInputAction* Action = NewObject<UInputAction>(this);
	Action->ValueType = EInputActionValueType::Axis1D;
	Input.BindAction(Action, ETriggerEvent::Triggered, this, &ALCPawn::HandleAxis, MoveTemp(Handler));
	return Action;
}

void ALCPawn::HandleAxis(const FInputActionValue& Value, TFunction<void(float)> Handler)
{
	Handler(Value.Get<float>());
}

void ALCPawn::HandleLook(const FInputActionValue& Value)
{
	const FVector2D Delta = Value.Get<FVector2D>();
	AddControllerYawInput(Delta.X);
	AddControllerPitchInput(-Delta.Y);
}

void ALCPawn::SetupInputMappings(UEnhancedInputComponent& Input, UInputMappingContext& Context)
{
	auto Map = [&Context](UInputAction* Action, FKey Key, bool bNegate)
	{
		FEnhancedActionKeyMapping& Mapping = Context.MapKey(Action, Key);
		if (bNegate) Mapping.Modifiers.Add(NewObject<UInputModifierNegate>(&Context));
	};

	UInputAction* Forward = MakeAxis(Input, [this](float Value) { MoveForward(Value); });
	UInputAction* Right = MakeAxis(Input, [this](float Value) { MoveRight(Value); });
	UInputAction* Up = MakeAxis(Input, [this](float Value) { MoveUp_World(Value); });
	UInputAction* Speed = MakeAxis(Input, [this](float Value) { SetSpeedScale(GetSpeedScale() * FMath::Pow(SpeedStep, Value)); });

	const FKey Left = bAzerty ? EKeys::Q : EKeys::A;
	const FKey Down = bAzerty ? EKeys::A : EKeys::Q;
	Map(Forward, bAzerty ? EKeys::Z : EKeys::W, false);
	Map(Forward, EKeys::S, true);
	Map(Right, EKeys::D, false);
	Map(Right, Left, true);
	Map(Up, EKeys::E, false);
	Map(Up, Down, true);
	Map(Speed, EKeys::MouseWheelAxis, false);

	UInputAction* Look = NewObject<UInputAction>(this);
	Look->ValueType = EInputActionValueType::Axis2D;
	Context.MapKey(Look, EKeys::Mouse2D);
	Input.BindAction(Look, ETriggerEvent::Triggered, this, &ALCPawn::HandleLook);
}

const UFloatingPawnMovement* ALCPawn::GetDefaultMovement() const
{
	return Cast<UFloatingPawnMovement>(GetDefault<ALCPawn>(GetClass())->GetMovementComponent());
}

double ALCPawn::GetSpeedScale() const
{
	const UFloatingPawnMovement* Movement = Cast<UFloatingPawnMovement>(GetMovementComponent());
	const UFloatingPawnMovement* Default = GetDefaultMovement();
	return Movement && Default && Default->MaxSpeed > 0 ? static_cast<double>(Movement->MaxSpeed) / Default->MaxSpeed : 1.0;
}

void ALCPawn::SetSpeedScale(double Scale)
{
	UFloatingPawnMovement* Movement = Cast<UFloatingPawnMovement>(GetMovementComponent());
	const UFloatingPawnMovement* Default = GetDefaultMovement();
	if (!Movement || !Default || Default->MaxSpeed <= 0.f) return;
	Scale = FMath::Clamp(Scale, 1.0 / Default->MaxSpeed, 1e18 / Default->MaxSpeed);
	Movement->MaxSpeed = Default->MaxSpeed * Scale;
	Movement->Acceleration = FMath::Min<double>(Default->Acceleration * Scale, 1e30);
	Movement->Deceleration = FMath::Min<double>(Default->Deceleration * Scale, 1e30);
	Movement->Velocity = Movement->Velocity.GetClampedToMaxSize(Movement->MaxSpeed);
}
