// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "Coordinates/LCSphereGravitySubsystem.h"
#include "Coordinates/LCSphereGravitySettings.h"
#include "Coordinates/GlobalCoordinates.h"
#include "Coordinates/LevelCoordinates.h"

#include "Chaos/SimCallbackObject.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "PBDRigidsSolver.h"
#include "Runtime/Launch/Resources/Version.h"

struct FLCSphereGravityInput : public Chaos::FSimCallbackInput
{
	TArray<FVector4> Spheres;
	double GravityZ = 0;
	int32 GravityGroupIndex = 1;

	void Reset()
	{
		Spheres.Reset();
		GravityZ = 0;
		GravityGroupIndex = 1;
	}
};

class FLCSphereGravityCallback : public Chaos::TSimCallbackObject<FLCSphereGravityInput>
{
private:
	TArray<FVector4> Spheres;
	double GravityZ = 0;
	int32 GravityGroupIndex = 1;

	virtual void OnPreSimulate_Internal() override
	{
		if (const FLCSphereGravityInput* Input = GetConsumerInput_Internal())
		{
			Spheres = Input->Spheres;
			GravityZ = Input->GravityZ;
			GravityGroupIndex = Input->GravityGroupIndex;
		}

		if (GravityZ == 0.0) return;

		for (auto& Particle : GetSolver()->CastChecked().GetEvolution()->GetParticles().GetActiveParticlesView())
		{
			if (Particle.GravityGroupIndex() != GravityGroupIndex || !Particle.GravityEnabled() || Particle.ObjectState() != Chaos::EObjectStateType::Dynamic) continue;
#if ENGINE_MAJOR_VERSION > 5 || (ENGINE_MAJOR_VERSION == 5 && ENGINE_MINOR_VERSION >= 4)
			const FVector Pos = Particle.GetX();
#else
			const FVector Pos = Particle.X();
#endif
			Particle.AddForce(Up(Pos) * (GravityZ * Particle.M()));
		}
	}

	FVector Up(const FVector& Location) const
	{
		const FVector4* Nearest = nullptr;
		double NearestDistance = TNumericLimits<double>::Max();
		for (const FVector4& Sphere : Spheres)
		{
			const double Distance = FMath::Abs(FVector::Distance(Location, FVector(Sphere)) - Sphere.W);
			if (Distance < NearestDistance)
			{
				NearestDistance = Distance;
				Nearest = &Sphere;
			}
		}
		return Nearest ? (Location - FVector(*Nearest)).GetSafeNormal() : FVector::UpVector;
	}
};

void ULCSphereGravitySubsystem::OnWorldBeginPlay(UWorld& InWorld)
{
	Super::OnWorldBeginPlay(InWorld);

	FPhysScene* Scene = InWorld.GetPhysicsScene();
	Chaos::FPhysicsSolver* Solver = Scene ? Scene->GetSolver() : nullptr;
	if (!Solver) return;

	GravityGroupIndex = FMath::Clamp(GetDefault<ULCSphereGravitySettings>()->GravityGroupIndex, 1, 7);
	const int32 Group = GravityGroupIndex;
	Solver->EnqueueCommandImmediate([Solver, Group]()
	{
		Solver->GetEvolution()->GetGravityForces().SetAcceleration(FVector::ZeroVector, Group);
	});
	Callback = Solver->CreateAndRegisterSimCallbackObject_External<FLCSphereGravityCallback>();
	PushInput(InWorld, true);
}

void ULCSphereGravitySubsystem::Deinitialize()
{
	UWorld* World = GetWorld();
	FPhysScene* Scene = (Callback && World) ? World->GetPhysicsScene() : nullptr;
	if (Chaos::FPhysicsSolver* Solver = Scene ? Scene->GetSolver() : nullptr) Solver->UnregisterAndFreeSimCallbackObject_External(Callback);
	Callback = nullptr;
	Super::Deinitialize();
}

void ULCSphereGravitySubsystem::Tick(float DeltaTime)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("LCSphereGravity::Tick");
	Super::Tick(DeltaTime);
	if (Callback && GetWorld()) PushInput(*GetWorld(), false);
}

void ULCSphereGravitySubsystem::PushInput(UWorld& World, bool bForce)
{
	CurrentSpheres.Reset();
	ALevelCoordinates::ForEachInWorld(&World, [this](ALevelCoordinates* Body)
	{
		if (!Body->IsHidden() && UGlobalCoordinates::IsSphere(Body->GlobalCoordinates))
		{
			CurrentSpheres.Emplace(Body->GlobalCoordinates->SphereCenter(), Body->GlobalCoordinates->BodyRadiusCm);
		}
	});
	const double GravityZ = World.GetGravityZ();
	if (!bForce && CurrentSpheres == LastSpheres && GravityZ == LastGravityZ) return;
	LastSpheres = CurrentSpheres;
	LastGravityZ = GravityZ;

	FLCSphereGravityInput* Input = Callback->GetProducerInputData_External();
	Input->Spheres = LastSpheres;
	Input->GravityZ = GravityZ;
	Input->GravityGroupIndex = GravityGroupIndex;
}

TStatId ULCSphereGravitySubsystem::GetStatId() const
{
	RETURN_QUICK_DECLARE_CYCLE_STAT(ULCSphereGravitySubsystem, STATGROUP_Tickables);
}

bool ULCSphereGravitySubsystem::DoesSupportWorldType(const EWorldType::Type WorldType) const
{
	return GetDefault<ULCSphereGravitySettings>()->bEnabled && (WorldType == EWorldType::Game || WorldType == EWorldType::PIE);
}
