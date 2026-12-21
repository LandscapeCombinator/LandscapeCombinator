// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "LandscapeCombinator/LandscapeMesh.h"
#include "Coordinates/LevelCoordinates.h"
#include "LandscapeCombinator/LandscapeMeshSpawner.h"
#include "LandscapeCombinator/LogLandscapeCombinator.h"
#include "GDALInterface/GDALInterface.h"
#include "ConcurrencyHelpers/Concurrency.h"
#include "ConcurrencyHelpers/LCReporter.h"
#include "LCCommon/LCDynamicMeshComponent.h"

#include "ConstrainedDelaunay2.h"
#include "PhysicsEngine/BodySetup.h"
#include "Engine/World.h"
#include "Engine/CollisionProfile.h"
#include "GeometryScript/MeshUVFunctions.h"
#include "DynamicMesh/MeshNormals.h"
#include "Kismet/GameplayStatics.h"
#include "Misc/ScopeExit.h"
#include "Misc/ScopeLock.h"
#include "Stats/StatsMisc.h"
#include "HAL/Event.h"
#include "UObject/GarbageCollection.h"
#include <atomic>

using namespace UE::Geometry;

#define LOCTEXT_NAMESPACE "FLandscapeCombinatorModule"

FCriticalSection ALandscapeMesh::RegistryLock;
TArray<FRegisteredHeightmap> ALandscapeMesh::GRegisteredHeightmaps;

ALandscapeMesh::ALandscapeMesh()
{
	MeshComponent = CreateDefaultSubobject<ULCDynamicMeshComponent>(TEXT("MeshComponent"));
	MeshComponent->SetMobility(EComponentMobility::Static);
	MeshComponent->SetCollisionProfileName("BlockAll");
	MeshComponent->SetComplexAsSimpleCollisionEnabled(true);
	MeshComponent->bUseAsyncCooking = true;

	RootComponent = MeshComponent;
}

void ALandscapeMesh::BeginPlay()
{
	Super::BeginPlay();

	if (IsValid(MeshComponent)) MeshComponent->RecreatePhysicsState();
}

void ALandscapeMesh::PostRegisterAllComponents()
{
	Super::PostRegisterAllComponents();

	// Register landscapes so that later landscapes crop them
	const UWorld* ThisWorld = GetWorld();
	if (IsValid(ThisWorld) && !ThisWorld->IsGameWorld())
	{
		const TArray<FRegisteredHeightmap> Entries = MakeRegistryEntries(this, GetFName());
		if (!Entries.IsEmpty())
		{
			const TWeakObjectPtr<ALandscapeMesh> SelfWeak(this);
			FScopeLock Lock(&RegistryLock);
			GRegisteredHeightmaps.RemoveAll([&SelfWeak](const FRegisteredHeightmap& Entry) {
				return !Entry.Mesh.IsValid(false, true) || Entry.Mesh.HasSameIndexAndSerialNumber(SelfWeak);
			});
			GRegisteredHeightmaps.Append(Entries);
		}
	}

	if (bHasCookedCollisionThisSession) return;
	if (!IsValid(MeshComponent) || !IsValid(MeshComponent->GetDynamicMesh())) return;
	if (MeshComponent->GetDynamicMesh()->GetMeshRef().TriangleCount() == 0) return;

	bHasCookedCollisionThisSession = true;

	TWeakObjectPtr<ALandscapeMesh> WeakThis(this);
	Async(EAsyncExecution::TaskGraph, [WeakThis]()
	{
		CookCollisionFromCurrentMesh(WeakThis);
	});
}

void ALandscapeMesh::Destroyed()
{
	MeshGenerationCounter.Increment();

	const UWorld* ThisWorld = GetWorld();
	const bool bTeardown = IsEngineExitRequested() || !IsValid(ThisWorld) || ThisWorld->bIsTearingDown;
	Unregister(this, !bTeardown);

	Super::Destroyed();
}

void ALandscapeMesh::Clear()
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR(__FUNCTION__);

	Modify();

	{
		FScopeLock Lock(&HeightmapsLock);
		Heightmaps.Empty();
		BuiltCoverage.Empty();
	}
	Unregister(this);

	if (IsValid(MeshComponent) && IsValid(MeshComponent->GetDynamicMesh()))
	{
		MeshComponent->GetDynamicMesh()->GetMeshRef().Clear();
		MeshComponent->MarkRenderStateDirty();
	}
}

bool ALandscapeMesh::AddHeightmap(int InPriority, FVector4d Coordinates, UGlobalCoordinates* GlobalCoordinates, FString File, FName OwnerName, double UnknownSeaDepth, bool* OutHasValidPoints)
{
	return AddHeightmap(this, InPriority, Coordinates, GlobalCoordinates, File, OwnerName, UnknownSeaDepth, OutHasValidPoints);
}

bool ALandscapeMesh::AddHeightmap(const TWeakObjectPtr<ALandscapeMesh>& WeakThis, int InPriority, FVector4d Coordinates, const TWeakObjectPtr<UGlobalCoordinates>& WeakCoordinates, FString File, FName OwnerName, double UnknownSeaDepth, bool* OutHasValidPoints)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR(__FUNCTION__);
	if (OutHasValidPoints) *OutHasValidPoints = false;

	double LeftCoord = Coordinates[0];
	double RightCoord = Coordinates[1];
	double BottomCoord = Coordinates[2];
	double TopCoord = Coordinates[3];
	int InWidth = 0;
	int InHeight = 0;
	TArray<float> Data;

	{
		TRACE_CPUPROFILER_EVENT_SCOPE_STR("ALandscapeMesh::AddHeightmap::ReadFile");
		if (!GDALInterface::ReadHeightmapFromFile(File, InWidth, InHeight, Data))
		{
			LCReporter::ShowError(FText::Format(LOCTEXT("HeightmapError", "Could not read heightmap from file: {0}"), FText::FromString(File)));
			return false;
		}
	}

	if (UnknownSeaDepth > 0 && InWidth > 0 && InHeight > 0)
	{
		const float SeaDepthMeters = static_cast<float>(-UnknownSeaDepth / 100);
		TBitArray<> ZeroMask(false, Data.Num());
		for (int32 Index = 0; Index < Data.Num(); ++Index)
		{
			ZeroMask[Index] = FMath::IsFinite(Data[Index]) && FMath::IsNearlyZero(Data[Index], 0.01f);
		}
		for (int32 j = 0; j < InHeight; ++j)
		{
			for (int32 i = 0; i < InWidth; ++i)
			{
				const int32 Index = j * InWidth + i;
				if (!ZeroMask[Index]) continue;
				bool bInterior = true;
				for (int32 dj = FMath::Max(0, j - 1); dj <= FMath::Min(InHeight - 1, j + 1) && bInterior; ++dj)
				{
					for (int32 di = FMath::Max(0, i - 1); di <= FMath::Min(InWidth - 1, i + 1); ++di)
					{
						if (!ZeroMask[dj * InWidth + di])
						{
							bInterior = false;
							break;
						}
					}
				}
				if (bInterior) Data[Index] = SeaDepthMeters;
			}
		}
	}

	TArray<FVector> NewPoints;
	FVector4d NewRect(DBL_MAX, -DBL_MAX, DBL_MAX, -DBL_MAX);
	int32 ValidCount = 0;

	bool bIsSphere = false;
	{
		TRACE_CPUPROFILER_EVENT_SCOPE_STR("ALandscapeMesh::AddHeightmap::BuildPoints");
		FGCScopeGuard GCScope;
		UGlobalCoordinates* GlobalCoordinates = WeakCoordinates.Get();
		if (!WeakThis.IsValid(false, true) || !IsValid(GlobalCoordinates)) return false;
		bIsSphere = UGlobalCoordinates::IsSphere(GlobalCoordinates);
		NewPoints.SetNum(InWidth * InHeight);
		for (int32 j = 0; j < InHeight; ++j)
		{
			for (int32 i = 0; i < InWidth; ++i)
			{
				const int32 Idx = i + j * InWidth;
				const float Sample = Data[Idx];
				if (!FMath::IsFinite(Sample))
				{
					NewPoints[Idx] = FVector(NAN, NAN, NAN);
					continue;
				}
				double X = LeftCoord + (i + 0.5) * (RightCoord - LeftCoord) / InWidth;
				double Y = TopCoord - (j + 0.5) * (TopCoord - BottomCoord) / InHeight;
				float Z = Sample * 100;
				FVector Point;
				if (bIsSphere)
				{
					Point = GlobalCoordinates->ToWorld(X, Y, Z);
				}
				else
				{
					FVector2D UnrealCoordinates;
					GlobalCoordinates->GetUnrealCoordinatesFromCRS(X, Y, UnrealCoordinates);
					Point = FVector(UnrealCoordinates.X, UnrealCoordinates.Y, Z);
				}
				NewPoints[Idx] = Point;
				ValidCount++;

				NewRect[0] = FMath::Min(NewRect[0], Point.X);
				NewRect[1] = FMath::Max(NewRect[1], Point.X);
				NewRect[2] = FMath::Min(NewRect[2], Point.Y);
				NewRect[3] = FMath::Max(NewRect[3], Point.Y);
			}
		}
	}

	if (ValidCount == 0) return true;
	if (OutHasValidPoints) *OutHasValidPoints = true;

	if (bIsSphere)
	{
		const double HalfPixelLong = 0.5 * (RightCoord - LeftCoord) / InWidth;
		const double HalfPixelLat = 0.5 * (TopCoord - BottomCoord) / InHeight;
		NewRect = FVector4d(LeftCoord + HalfPixelLong, RightCoord - HalfPixelLong, BottomCoord + HalfPixelLat, TopCoord - HalfPixelLat);
	}

	FLandscapeMeshHeightmap NewHeightmap;
	NewHeightmap.Owner = OwnerName;
	NewHeightmap.SourceCoordinates = Coordinates;
	NewHeightmap.Priority = InPriority;
	NewHeightmap.Width = InWidth;
	NewHeightmap.Height = InHeight;
	NewHeightmap.Rect = NewRect;
	NewHeightmap.Points = MoveTemp(NewPoints);

	TSharedPtr<FLandscapeHeightmapGrid> GridData = MakeShared<FLandscapeHeightmapGrid>();
	GridData->Width = InWidth;
	GridData->Height = InHeight;
	GridData->SourceCoordinates = Coordinates;
	if (ValidCount < InWidth * InHeight)
	{
		GridData->Valid.Init(true, InWidth * InHeight);
		for (int32 Index = 0; Index < InWidth * InHeight; ++Index)
		{
			if (!FMath::IsFinite(Data[Index])) GridData->Valid[Index] = false;
		}
	}
	NewHeightmap.GridData = GridData;

	return Concurrency::RunOnGameThreadThrottledAndWait([WeakThis, OwnerName, NewHeightmap = MoveTemp(NewHeightmap)]() mutable {
		ALandscapeMesh* StrongThis = WeakThis.Get();
		if (!IsValid(StrongThis)) return false;

		FScopeLock Lock(&StrongThis->HeightmapsLock);

		if (OwnerName.IsNone())
		{
			StrongThis->Heightmaps.Reset();
		}

		StrongThis->Modify();
		StrongThis->Heightmaps.Add(MoveTemp(NewHeightmap));
		StrongThis->BuiltCoverage.Empty();
		return true;
	});
}

bool ALandscapeMesh::HasHeightmap(FName OwnerName, const FVector4d& SourceCoordinates)
{
	FScopeLock Lock(&HeightmapsLock);
	return Heightmaps.ContainsByPredicate([&OwnerName, &SourceCoordinates](const FLandscapeMeshHeightmap& H) {
		return H.Owner == OwnerName && H.SourceCoordinates == SourceCoordinates;
	});
}

int32 ALandscapeMesh::RemoveHeightmaps(FName OwnerName)
{
	Modify();

	FScopeLock Lock(&HeightmapsLock);
	Heightmaps.RemoveAll([OwnerName](const FLandscapeMeshHeightmap& H) { return H.Owner == OwnerName; });
	BuiltCoverage.Empty();
	return Heightmaps.Num();
}

bool ALandscapeMesh::CookCollisionFromCurrentMesh()
{
	return CookCollisionFromCurrentMesh(this);
}

bool ALandscapeMesh::CookCollisionFromCurrentMesh(const TWeakObjectPtr<ALandscapeMesh>& WeakThis)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR(__FUNCTION__);

	if (IsInGameThread())
	{
		ALandscapeMesh* StrongThis = WeakThis.Get();
		if (!IsValid(StrongThis) || !IsValid(StrongThis->MeshComponent)) return false;
		if (StrongThis->MeshComponent->GetCollisionEnabled() == ECollisionEnabled::NoCollision) return true;
		UBodySetup* BodySetup = StrongThis->MeshComponent->GetBodySetup();
		if (!IsValid(BodySetup)) return false;
		BodySetup->CollisionTraceFlag = StrongThis->MeshComponent->CollisionType;
		BodySetup->bHasCookedCollisionData = true;
		BodySetup->InvalidatePhysicsData();
		BodySetup->CreatePhysicsMeshes();
		StrongThis->MeshComponent->RecreatePhysicsState();
		return true;
	}

	TSharedPtr<FCriticalSection, ESPMode::ThreadSafe> LocalCookLock;
	int64 ThisGeneration = 0;
	{
		FGCScopeGuard GCScope;
		ALandscapeMesh* StrongThis = WeakThis.Get();
		if (!IsValid(StrongThis)) return false;
		if (IsValid(StrongThis->MeshComponent) && StrongThis->MeshComponent->GetCollisionEnabled() == ECollisionEnabled::NoCollision) return true;
		LocalCookLock = StrongThis->CookLock;
		ThisGeneration = StrongThis->MeshGenerationCounter.GetValue();
	}

	FScopeLock Lock(LocalCookLock.Get());

	TSharedPtr<FEvent, ESPMode::ThreadSafe> CookDoneEvent = Concurrency::MakeSharedSynchEvent(false);
	if (!CookDoneEvent) return false;

	struct FCookWaitGuard
	{
		TSharedPtr<FEvent, ESPMode::ThreadSafe> Event;
		explicit FCookWaitGuard(TSharedPtr<FEvent, ESPMode::ThreadSafe> InEvent) : Event(MoveTemp(InEvent)) {}
		UE_NONCOPYABLE(FCookWaitGuard)
		~FCookWaitGuard() { Signal(); }
		void Signal()
		{
			if (TSharedPtr<FEvent, ESPMode::ThreadSafe> Local = MoveTemp(Event))
			{
				Local->Trigger();
			}
		}
	};

	TSharedPtr<FCookWaitGuard, ESPMode::ThreadSafe> CookGuard = MakeShared<FCookWaitGuard, ESPMode::ThreadSafe>(CookDoneEvent);
	TSharedRef<std::atomic<bool>, ESPMode::ThreadSafe> bCookInstalled = MakeShared<std::atomic<bool>, ESPMode::ThreadSafe>(false);
	TSharedRef<std::atomic<bool>, ESPMode::ThreadSafe> bSuperseded = MakeShared<std::atomic<bool>, ESPMode::ThreadSafe>(false);

	const bool bDispatched = Concurrency::RunOnGameThreadThrottledAndWait([WeakThis, ThisGeneration, CookGuard, bCookInstalled, bSuperseded]()
	{
		ALandscapeMesh* StrongThis = WeakThis.Get();
		if (!IsValid(StrongThis)) return false;
		ULCDynamicMeshComponent* LCComp = Cast<ULCDynamicMeshComponent>(StrongThis->MeshComponent);
		if (!IsValid(LCComp)) return false;
		if (StrongThis->MeshGenerationCounter.GetValue() != ThisGeneration) { bSuperseded->store(true, std::memory_order_release); return false; }
		if (LCComp->GetCollisionEnabled() == ECollisionEnabled::NoCollision) { bCookInstalled->store(true, std::memory_order_release); return false; }

		LCComp->CookCollisionAsync(FOnAsyncPhysicsCookFinished::CreateLambda([CookGuard, bCookInstalled](bool bInstalled)
		{
			bCookInstalled->store(bInstalled, std::memory_order_release);
			CookGuard->Signal();
		}));
		return true;
	});

	CookGuard.Reset();
	if (!bDispatched) return bSuperseded->load(std::memory_order_acquire) || bCookInstalled->load(std::memory_order_acquire);
	if (!Concurrency::WaitForEvent(CookDoneEvent.Get())) return false;
	return bCookInstalled->load(std::memory_order_acquire) || bSuperseded->load(std::memory_order_acquire);
}

bool ALandscapeMesh::IsPointCoveredByHigherOrEqualPriority(const FVector2D& Point, int Priority, const UGlobalCoordinates* GlobalCoordinates, const TWeakObjectPtr<ALandscapeMesh>& SelfWeak, FName SelfName)
{
	FScopeLock Lock(&RegistryLock);

	for (const FRegisteredHeightmap& Entry : GRegisteredHeightmaps)
	{
		if (!Entry.Mesh.IsValid(false, true) || Entry.Mesh.HasSameIndexAndSerialNumber(SelfWeak)) continue;
		if (Entry.Priority < Priority) continue;
		if (Entry.Priority == Priority && Entry.MeshName.Compare(SelfName) < 0) continue;

		if (Point.X >= Entry.Rect[0] && Point.X <= Entry.Rect[1] &&
			Point.Y >= Entry.Rect[2] && Point.Y <= Entry.Rect[3])
		{
			if (!Entry.GridData || !Entry.GridData->HasInvalid() || Entry.GridData->IsPointValid(Point, GlobalCoordinates)) return true;
		}
	}

	return false;
}

void ALandscapeMesh::EnsureGridData(FLandscapeMeshHeightmap& Heightmap)
{
	if (Heightmap.GridData || Heightmap.Width <= 1 || Heightmap.Height <= 1 || Heightmap.Points.Num() != Heightmap.Width * Heightmap.Height) return;

	TSharedPtr<FLandscapeHeightmapGrid> GridData = MakeShared<FLandscapeHeightmapGrid>();
	GridData->Width = Heightmap.Width;
	GridData->Height = Heightmap.Height;
	GridData->SourceCoordinates = Heightmap.SourceCoordinates;

	bool bHasInvalid = false;
	for (const FVector& P : Heightmap.Points)
	{
		if (P.ContainsNaN())
		{
			bHasInvalid = true;
			break;
		}
	}
	if (bHasInvalid)
	{
		GridData->Valid.Init(true, Heightmap.Points.Num());
		for (int32 Index = 0; Index < Heightmap.Points.Num(); ++Index)
		{
			if (Heightmap.Points[Index].ContainsNaN()) GridData->Valid[Index] = false;
		}
	}
	Heightmap.GridData = GridData;
}

TArray<FRegisteredHeightmap> ALandscapeMesh::MakeRegistryEntries(ALandscapeMesh* Mesh, FName MeshName)
{
	TArray<FRegisteredHeightmap> Entries;

	FScopeLock Lock(&Mesh->HeightmapsLock);
	for (FLandscapeMeshHeightmap& Heightmap : Mesh->Heightmaps)
	{
		EnsureGridData(Heightmap);
		FRegisteredHeightmap Entry;
		Entry.Priority = Heightmap.Priority;
		Entry.Rect = Heightmap.Rect;
		Entry.Mesh = Mesh;
		Entry.MeshName = MeshName;
		Entry.GridData = Heightmap.GridData;
		Entries.Add(Entry);
	}
	return Entries;
}

void ALandscapeMesh::CollectMeshesCroppedBy(const TArray<FRegisteredHeightmap>& Entries, const TWeakObjectPtr<ALandscapeMesh>& Skip, TArray<TWeakObjectPtr<ALandscapeMesh>>& OutMeshes)
{
	for (const FRegisteredHeightmap& Entry : GRegisteredHeightmaps)
	{
		if (!Entry.Mesh.IsValid(false, true) || Entry.Mesh.HasSameIndexAndSerialNumber(Skip)) continue;

		for (const FRegisteredHeightmap& Other : Entries)
		{
			if (Entry.Priority > Other.Priority) continue;

			const bool bOverlaps =
				Entry.Rect[0] <= Other.Rect[1] && Entry.Rect[1] >= Other.Rect[0] &&
				Entry.Rect[2] <= Other.Rect[3] && Entry.Rect[3] >= Other.Rect[2];

			if (bOverlaps)
			{
				OutMeshes.AddUnique(Entry.Mesh);
				break;
			}
		}
	}
}

void ALandscapeMesh::RegenerateWithOwnSettings(const TArray<TWeakObjectPtr<ALandscapeMesh>>& Meshes, const FLastMeshSettings& Fallback, bool bAsync)
{
	auto Work = [Meshes, Fallback]()
	{
		for (const TWeakObjectPtr<ALandscapeMesh>& WeakMesh : Meshes)
		{
			TSharedPtr<FRebuildState, ESPMode::ThreadSafe> State;
			{
				FGCScopeGuard GCScope;
				ALandscapeMesh* Mesh = WeakMesh.Get();
				if (!IsValid(Mesh)) continue;
				State = Mesh->RebuildState;
			}

			State->bPending.store(true);
			while (State->bPending.load())
			{
				if (!State->Lock.TryLock()) break;
				ON_SCOPE_EXIT { State->Lock.Unlock(); };

				while (State->bPending.exchange(false))
				{
					if (!HasCoverageChanged(WeakMesh)) continue;

					FLastMeshSettings Settings;
					FString ActorLabel;
					{
						FGCScopeGuard GCScope;
						ALandscapeMesh* Mesh = WeakMesh.Get();
						if (!IsValid(Mesh)) { State->bPending.store(false); break; }
						Settings = Mesh->GetLastSettings();
						if (!Settings.bValid) Settings = Fallback;
						if (!Settings.bValid) ActorLabel = Mesh->GetActorNameOrLabel();
					}
					if (!Settings.bValid)
					{
						UE_LOG(LogLandscapeCombinator, Warning, TEXT("Cannot rebuild %s: its generation settings are unknown. Please regenerate it manually."), *ActorLabel);
						State->bPending.store(false);
						break;
					}

					RegenerateMesh(WeakMesh, Settings);
				}
			}
		}
	};

	if (bAsync) Concurrency::RunAsync(Work);
	else Work();
}

void ALandscapeMesh::RegisterAndCutLowerPriority(const TWeakObjectPtr<ALandscapeMesh>& WeakMesh, const FLastMeshSettings& Settings)
{
	TArray<FRegisteredHeightmap> NewEntries;
	{
		FGCScopeGuard GCScope;
		ALandscapeMesh* Mesh = WeakMesh.Get();
		if (!IsValid(Mesh)) return;
		NewEntries = MakeRegistryEntries(Mesh, Mesh->GetFName());
	}

	TArray<FRegisteredHeightmap> OldEntries;
	TArray<TWeakObjectPtr<ALandscapeMesh>> MeshesToRebuild;

	{
		FScopeLock Lock(&RegistryLock);

		for (const FRegisteredHeightmap& Entry : GRegisteredHeightmaps)
		{
			if (Entry.Mesh.HasSameIndexAndSerialNumber(WeakMesh)) OldEntries.Add(Entry);
		}

		GRegisteredHeightmaps.RemoveAll([&WeakMesh](const FRegisteredHeightmap& Entry) {
			return !Entry.Mesh.IsValid(false, true) || Entry.Mesh.HasSameIndexAndSerialNumber(WeakMesh);
		});

		GRegisteredHeightmaps.Append(NewEntries);
		CollectMeshesCroppedBy(NewEntries, WeakMesh, MeshesToRebuild);
		CollectMeshesCroppedBy(OldEntries, WeakMesh, MeshesToRebuild);
	}

	if (MeshesToRebuild.IsEmpty()) return;

	FLastMeshSettings Fallback = Settings;
	Fallback.bValid = true;
	RegenerateWithOwnSettings(MeshesToRebuild, Fallback, false);
}

FLastMeshSettings ALandscapeMesh::GetLastSettings()
{
	FScopeLock Lock(&HeightmapsLock);
	return LastSettings;
}

struct FLandscapeMeshGrid
{
	const FLandscapeMeshHeightmap& Heightmap;
	TBitArray<> Covered;
	TBitArray<> QuadSkipped;
	TArray<int32> VertexIds;

	explicit FLandscapeMeshGrid(const FLandscapeMeshHeightmap& InHeightmap) : Heightmap(InHeightmap)
	{
		Covered.Init(false, Heightmap.Points.Num());
		const int32 NumQuads = FMath::Max(0, (Heightmap.Width - 1) * (Heightmap.Height - 1));
		QuadSkipped.Init(false, NumQuads);
		VertexIds.Init(-1, Heightmap.Points.Num());
	}

	int32 GetOrAddVertex(FDynamicMesh3& Mesh, const FTransform& WorldToMesh, int32 GridIndex)
	{
		if (VertexIds[GridIndex] == -1)
		{
			VertexIds[GridIndex] = Mesh.AppendVertex(WorldToMesh.TransformPosition(Heightmap.Points[GridIndex]));
		}
		return VertexIds[GridIndex];
	}
};

static FVector2D GetRectPoint(const UGlobalCoordinates* GlobalCoordinates, const FVector& World)
{
	if (!UGlobalCoordinates::IsSphere(GlobalCoordinates)) return FVector2D(World.X, World.Y);

	double Long, Lat, Alt;
	GlobalCoordinates->FromWorld(World, Long, Lat, Alt);
	return FVector2D(Long, Lat);
}

TBitArray<> ALandscapeMesh::ComputeCoverage(int32 HeightmapIndex, const TArray<FLandscapeMeshHeightmap>& AllHeightmaps, const UGlobalCoordinates* GlobalCoordinates, const TWeakObjectPtr<ALandscapeMesh>& SelfWeak, FName SelfName)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("ALandscapeMesh::ComputeCoverage");

	const FLandscapeMeshHeightmap& Heightmap = AllHeightmaps[HeightmapIndex];
	const TArray<FVector>& Points = Heightmap.Points;
	TBitArray<> Covered(false, Points.Num());
	if (Points.IsEmpty()) return Covered;

	const FVector4d& SelfRect = Heightmap.Rect;
	auto OverlapsSelf = [&SelfRect](const FVector4d& R)
	{
		return R[0] <= SelfRect[1] && R[1] >= SelfRect[0] && R[2] <= SelfRect[3] && R[3] >= SelfRect[2];
	};

	struct FCoveringSource
	{
		FVector4d Rect;
		TSharedPtr<const FLandscapeHeightmapGrid> GridData;
	};
	TArray<FCoveringSource> CoveringSources;

	auto ConsiderSource = [&](int32 OtherPriority, bool bWinsTie, const FVector4d& Rect, const TSharedPtr<const FLandscapeHeightmapGrid>& GridData)
	{
		if (OtherPriority < Heightmap.Priority) return;
		if (OtherPriority == Heightmap.Priority && !bWinsTie) return;
		if (OverlapsSelf(Rect))
		{
			CoveringSources.Add({ Rect, GridData });
		}
	};

	{
		FScopeLock Lock(&RegistryLock);
		for (const FRegisteredHeightmap& Entry : GRegisteredHeightmaps)
		{
			if (!Entry.Mesh.IsValid(false, true) || Entry.Mesh.HasSameIndexAndSerialNumber(SelfWeak)) continue;
			ConsiderSource(Entry.Priority, Entry.MeshName.Compare(SelfName) >= 0, Entry.Rect, Entry.GridData);
		}
	}

	for (int32 OtherIndex = 0; OtherIndex < AllHeightmaps.Num(); ++OtherIndex)
	{
		if (OtherIndex == HeightmapIndex) continue;
		const FLandscapeMeshHeightmap& Other = AllHeightmaps[OtherIndex];
		ConsiderSource(Other.Priority, OtherIndex >= HeightmapIndex, Other.Rect, Other.GridData);
	}

	if (CoveringSources.IsEmpty()) return Covered;

	const int32 Width = Heightmap.Width;
	const int32 Height = Heightmap.Height;
	double OriginX = 0.0, StepX = 0.0, OriginY = 0.0, StepY = 0.0;
	if (ComputeLandscapeGridStep(Heightmap.SourceCoordinates, Width, Height, GlobalCoordinates, OriginX, StepX, OriginY, StepY))
	{
		for (const FCoveringSource& Source : CoveringSources)
		{
			const FVector4d& Rect = Source.Rect;
			const double FxA = (Rect[0] - OriginX) / StepX - 0.5;
			const double FxB = (Rect[1] - OriginX) / StepX - 0.5;
			const double FyA = (Rect[2] - OriginY) / StepY - 0.5;
			const double FyB = (Rect[3] - OriginY) / StepY - 0.5;
			const int32 iMin = FMath::Max(0, FMath::CeilToInt(FMath::Min(FxA, FxB) - 1e-6));
			const int32 iMax = FMath::Min(Width - 1, FMath::FloorToInt(FMath::Max(FxA, FxB) + 1e-6));
			const int32 jMin = FMath::Max(0, FMath::CeilToInt(FMath::Min(FyA, FyB) - 1e-6));
			const int32 jMax = FMath::Min(Height - 1, FMath::FloorToInt(FMath::Max(FyA, FyB) + 1e-6));
			if (iMin > iMax || jMin > jMax) continue;
			if (!Source.GridData || !Source.GridData->HasInvalid())
			{
				for (int32 j = jMin; j <= jMax; ++j)
				{
					const int32 RowOffset = j * Width;
					for (int32 i = iMin; i <= iMax; ++i)
					{
						Covered[RowOffset + i] = true;
					}
				}
			}
			else
			{
				for (int32 j = jMin; j <= jMax; ++j)
				{
					const int32 RowOffset = j * Width;
					const double Y = OriginY + (j + 0.5) * StepY;
					for (int32 i = iMin; i <= iMax; ++i)
					{
						if (Covered[RowOffset + i]) continue;
						const double X = OriginX + (i + 0.5) * StepX;
						if (Source.GridData->IsPointValid(FVector2D(X, Y), GlobalCoordinates))
						{
							Covered[RowOffset + i] = true;
						}
					}
				}
			}
		}
		return Covered;
	}

	for (int32 Index = 0; Index < Points.Num(); ++Index)
	{
		if (Heightmap.GridData && !Heightmap.GridData->IsValidIndex(Index)) continue;
		const FVector2D Point2D = GetRectPoint(GlobalCoordinates, Points[Index]);
		for (const FCoveringSource& Source : CoveringSources)
		{
			const FVector4d& Rect = Source.Rect;
			if (Point2D.X >= Rect[0] && Point2D.X <= Rect[1] &&
				Point2D.Y >= Rect[2] && Point2D.Y <= Rect[3])
			{
				if (!Source.GridData || !Source.GridData->HasInvalid() || Source.GridData->IsPointValid(Point2D, GlobalCoordinates))
				{
					Covered[Index] = true;
					break;
				}
			}
		}
	}
	return Covered;
}

bool ALandscapeMesh::HasCoverageChanged(const TWeakObjectPtr<ALandscapeMesh>& WeakThis)
{
	TArray<FLandscapeMeshHeightmap> LocalHeightmaps;
	TArray<TBitArray<>> LocalCoverage;
	{
		FGCScopeGuard GCScope;
		ALandscapeMesh* StrongThis = WeakThis.Get();
		if (!IsValid(StrongThis)) return false;
		FScopeLock Lock(&StrongThis->HeightmapsLock);
		LocalHeightmaps = StrongThis->Heightmaps;
		LocalCoverage = StrongThis->BuiltCoverage;
	}
	if (LocalHeightmaps.Num() != LocalCoverage.Num()) return true;

	TWeakObjectPtr<UGlobalCoordinates> WeakCoords;
	FName SelfName = NAME_None;
	if (!Concurrency::RunOnGameThreadAndWait([WeakThis, &WeakCoords, &SelfName]() {
		ALandscapeMesh* StrongThis = WeakThis.Get();
		if (!IsValid(StrongThis)) return false;
		WeakCoords = ALevelCoordinates::GetGlobalCoordinatesFor(StrongThis, false).Get();
		SelfName = StrongThis->GetFName();
		return true;
	})) return false;

	for (FLandscapeMeshHeightmap& H : LocalHeightmaps) EnsureGridData(H);
	FGCScopeGuard GCScope;
	const UGlobalCoordinates* GlobalCoordinates = WeakCoords.Get();
	for (int32 Index = 0; Index < LocalHeightmaps.Num(); ++Index)
	{
		if (ComputeCoverage(Index, LocalHeightmaps, GlobalCoordinates, WeakThis, SelfName) != LocalCoverage[Index]) return true;
	}
	return false;
}

void ALandscapeMesh::BuildGridForHeightmap(FDynamicMesh3& Mesh, FLandscapeMeshGrid& Grid, const FTransform& WorldToMesh, EGridSplitDirection SplitDirection)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("ALandscapeMesh::RegenerateMesh::BuildGridMesh");

	const int32 Width = Grid.Heightmap.Width;
	const int32 Height = Grid.Heightmap.Height;
	const TArray<FVector>& Points = Grid.Heightmap.Points;

	for (int32 j = 0; j < Height - 1; ++j)
	{
		for (int32 i = 0; i < Width - 1; ++i)
		{
			int32 TopLeft = i + j * Width;
			int32 TopRight = (i + 1) + j * Width;
			int32 BottomLeft = i + (j + 1) * Width;
			int32 BottomRight = (i + 1) + (j + 1) * Width;

			const bool bInvalidCorner = Points[TopLeft].ContainsNaN() || Points[TopRight].ContainsNaN() || Points[BottomLeft].ContainsNaN() || Points[BottomRight].ContainsNaN();
			const bool bCovered = Grid.Covered[TopLeft] || Grid.Covered[TopRight] || Grid.Covered[BottomLeft] || Grid.Covered[BottomRight];
			bool bSkipQuad = bInvalidCorner || bCovered;
			Grid.QuadSkipped[i + j * (Width - 1)] = bSkipQuad;

			if (bSkipQuad) continue;

			int32 A = Grid.GetOrAddVertex(Mesh, WorldToMesh, TopLeft);
			int32 B = Grid.GetOrAddVertex(Mesh, WorldToMesh, TopRight);
			int32 C = Grid.GetOrAddVertex(Mesh, WorldToMesh, BottomLeft);
			int32 D = Grid.GetOrAddVertex(Mesh, WorldToMesh, BottomRight);

			bool bSplitForward = (SplitDirection == EGridSplitDirection::Forward) ||
				(SplitDirection == EGridSplitDirection::Checkerboard && (i + j) % 2 == 0);

			if (bSplitForward)
			{
				Mesh.AppendTriangle(A, D, B);
				Mesh.AppendTriangle(A, C, D);
			}
			else
			{
				Mesh.AppendTriangle(A, C, B);
				Mesh.AppendTriangle(C, D, B);
			}
		}
	}
}

namespace
{
	constexpr double MaxApronAngle = 85.0;
}

void ALandscapeMesh::BuildApronForHeightmap(FDynamicMesh3& Mesh, FLandscapeMeshGrid& Grid, const FTransform& WorldToMesh, const FLastMeshSettings& Settings, const UGlobalCoordinates* GlobalCoordinates)
{
	const TArray<FVector>& Points = Grid.Heightmap.Points;
	const int32 Width = Grid.Heightmap.Width;
	const int32 Height = Grid.Heightmap.Height;

	if (Settings.ApronLength <= 0 || Width <= 1 || Height <= 1) return;

	TRACE_CPUPROFILER_EVENT_SCOPE_STR("ALandscapeMesh::RegenerateMesh::BuildApron");

	auto IsQuadSkipped = [&](int32 qi, int32 qj) -> bool
	{
		if (qi < 0 || qi >= Width - 1 || qj < 0 || qj >= Height - 1) return true;
		return Grid.QuadSkipped[qi + qj * (Width - 1)];
	};

	auto IsInnerCutout = [&](int32 qi, int32 qj) -> bool
	{
		if (qi < 0 || qi >= Width - 1 || qj < 0 || qj >= Height - 1) return false;
		const int32 TL = qi + qj * Width;
		return Grid.Covered[TL] || Grid.Covered[TL + 1] || Grid.Covered[TL + Width] || Grid.Covered[TL + Width + 1];
	};

	struct FBoundaryEdge { int32 VaGrid; int32 VbGrid; };
	TArray<FBoundaryEdge> BoundaryEdges;

	struct FApronVertexAccum
	{
		FVector OutwardSum = FVector::ZeroVector;
		int32 OutwardCount = 0;
		int32 InnerCount = 0;
		double SlopeSum = 0.0;
		double CellSizeSum = 0.0;
		int32 ApronVertexId = -1;
	};

	TMap<int32, FApronVertexAccum> Vertices;

	auto AddBoundaryEdge = [&](int32 qi, int32 qj, int32 VaGrid, int32 VbGrid, bool bInner)
	{
		if (bInner && Settings.InnerApronCellMultiplier <= 0.0) return;

		const FVector& Va = Points[VaGrid];
		const FVector& Vb = Points[VbGrid];

		const FVector Mid = 0.5 * (Va + Vb);
		const FVector Up = UGlobalCoordinates::Up(GlobalCoordinates, Mid);
		FVector EdgeDir = Vb - Va;
		EdgeDir -= FVector::DotProduct(EdgeDir, Up) * Up;
		const double EdgeHorizontalLength = EdgeDir.Size();
		if (EdgeHorizontalLength <= UE_SMALL_NUMBER) return;
		EdgeDir /= EdgeHorizontalLength;

		FVector Perp = FVector::CrossProduct(Up, EdgeDir);

		FVector QuadCenter = 0.25 * (
			Points[qi + qj * Width] + Points[(qi + 1) + qj * Width] +
			Points[qi + (qj + 1) * Width] + Points[(qi + 1) + (qj + 1) * Width]);
		FVector ToCenter = QuadCenter - Mid;

		FVector Outward = (FVector::DotProduct(Perp, ToCenter) > 0.0) ? -Perp : Perp;

		double Cross = FVector::DotProduct(FVector::CrossProduct(EdgeDir, Outward), Up);
		int32 FinalVaGrid = VaGrid;
		int32 FinalVbGrid = VbGrid;
		if (Cross <= 0.0)
		{
			FinalVaGrid = VbGrid;
			FinalVbGrid = VaGrid;
		}

		const FVector FromCenter = Mid - QuadCenter;
		const double Rise = FVector::DotProduct(FromCenter, Up);
		const double Slope = FMath::Atan2(Rise, (FromCenter - Rise * Up).Size());

		BoundaryEdges.Add({ FinalVaGrid, FinalVbGrid });
		auto Accumulate = [&](int32 GridIdx)
		{
			FApronVertexAccum& Accum = Vertices.FindOrAdd(GridIdx);
			Accum.OutwardSum += Outward;
			Accum.SlopeSum += Slope;
			Accum.OutwardCount++;
			if (bInner)
			{
				Accum.CellSizeSum += EdgeHorizontalLength;
				Accum.InnerCount++;
			}
		};
		Accumulate(VaGrid);
		Accumulate(VbGrid);
	};

	for (int32 j = 0; j < Height - 1; ++j)
	{
		for (int32 i = 0; i < Width - 1; ++i)
		{
			if (IsQuadSkipped(i, j)) continue;

			int32 TopLeft = i + j * Width;
			int32 TopRight = (i + 1) + j * Width;
			int32 BottomLeft = i + (j + 1) * Width;
			int32 BottomRight = (i + 1) + (j + 1) * Width;

			if (IsQuadSkipped(i - 1, j)) AddBoundaryEdge(i, j, TopLeft, BottomLeft, IsInnerCutout(i - 1, j));
			if (IsQuadSkipped(i + 1, j)) AddBoundaryEdge(i, j, TopRight, BottomRight, IsInnerCutout(i + 1, j));
			if (IsQuadSkipped(i, j - 1)) AddBoundaryEdge(i, j, TopLeft, TopRight, IsInnerCutout(i, j - 1));
			if (IsQuadSkipped(i, j + 1)) AddBoundaryEdge(i, j, BottomLeft, BottomRight, IsInnerCutout(i, j + 1));
		}
	}

	auto GetOrAddApronVertex = [&](int32 GridIndex) -> int32
	{
		FApronVertexAccum* Accum = Vertices.Find(GridIndex);
		if (!Accum) return -1;

		if (Accum->ApronVertexId == -1)
		{
			const bool bUseInner = Accum->InnerCount > 0;
			const FVector Up = UGlobalCoordinates::Up(GlobalCoordinates, Points[GridIndex]);
			FVector Outward = Accum->OutwardSum;
			if (Outward.IsNearlyZero()) Outward = FVector::XAxisVector;
			Outward -= FVector::DotProduct(Outward, Up) * Up;
			const double L2 = Outward.SizeSquared();
			Outward = (Accum->OutwardCount == 2 && L2 > 0.5) ? Outward * (2.0 / L2) : Outward.GetSafeNormal();
			const int32 Count = FMath::Max(Accum->OutwardCount, 1);
			const double Slope = Accum->SlopeSum / Count;
			const double ExtraAngle = bUseInner ? Settings.InnerApronExtraAngle : Settings.ApronExtraAngle;
			const double Angle = FMath::Max(FMath::Min(Slope, 0.0) - FMath::DegreesToRadians(ExtraAngle), -FMath::DegreesToRadians(MaxApronAngle));
			const double CosA = FMath::Cos(Angle);
			double EffectiveLength = Settings.ApronLength;
			if (bUseInner)
			{
				const double CellSize = Accum->CellSizeSum / Accum->InnerCount;
				const double MaxHorizontal = Settings.InnerApronCellMultiplier * CellSize;
				const double InnerMaxLength = (CosA > UE_SMALL_NUMBER) ? (MaxHorizontal / CosA) : MaxHorizontal;
				EffectiveLength = FMath::Min(Settings.ApronLength, InnerMaxLength);
			}
			const FVector ApronPos = Points[GridIndex] + Outward * (EffectiveLength * CosA) + Up * (EffectiveLength * FMath::Sin(Angle));
			Accum->ApronVertexId = Mesh.AppendVertex(WorldToMesh.TransformPosition(ApronPos));
		}
		return Accum->ApronVertexId;
	};

	for (const FBoundaryEdge& Edge : BoundaryEdges)
	{
		int32 Va = Grid.GetOrAddVertex(Mesh, WorldToMesh, Edge.VaGrid);
		int32 Vb = Grid.GetOrAddVertex(Mesh, WorldToMesh, Edge.VbGrid);
		int32 ApronA = GetOrAddApronVertex(Edge.VaGrid);
		int32 ApronB = GetOrAddApronVertex(Edge.VbGrid);

		Mesh.AppendTriangle(Va, ApronA, ApronB);
		Mesh.AppendTriangle(Va, ApronB, Vb);
	}
}

void ALandscapeMesh::FillGapsWithCDT(FDynamicMesh3& Mesh, const FTransform& WorldToMesh, const TArray<FLandscapeMeshHeightmap>& AllHeightmaps, const UGlobalCoordinates* GlobalCoordinates, const TWeakObjectPtr<ALandscapeMesh>& SelfWeak, FName SelfName, const FString& ActorLabel)
{
	if (Mesh.TriangleCount() == 0) return;

	TRACE_CPUPROFILER_EVENT_SCOPE_STR("ALandscapeMesh::RegenerateMesh::ConstrainedDelaunay");

	auto Area2 = [&Mesh](int32 A, int32 B, int32 C) -> double
	{
		const FVector3d PA = Mesh.GetVertex(A);
		const FVector3d PB = Mesh.GetVertex(B);
		const FVector3d PC = Mesh.GetVertex(C);
		return (PB.X - PA.X) * (PC.Y - PA.Y) - (PB.Y - PA.Y) * (PC.X - PA.X);
	};

	auto SortedKey = [](int32 A, int32 B, int32 C)
	{
		if (A > B) Swap(A, B);
		if (B > C) Swap(B, C);
		if (A > B) Swap(A, B);
		return FIntVector(A, B, C);
	};

	FConstrainedDelaunay2d CDT;
	CDT.bOrientedEdges = false;

	CDT.Vertices.SetNum(Mesh.MaxVertexID());
	for (int32 VertexId : Mesh.VertexIndicesItr())
	{
		const FVector3d P = Mesh.GetVertex(VertexId);
		CDT.Vertices[VertexId] = FVector2d(P.X, P.Y);
	}

	for (int32 EdgeId : Mesh.EdgeIndicesItr())
		CDT.Edges.Add(Mesh.GetEdgeV(EdgeId));

	TSet<FIntVector> ExistingTriangles;
	double ExpectedSign = 0.0;
	for (int32 TriangleId : Mesh.TriangleIndicesItr())
	{
		const FIndex3i T = Mesh.GetTriangle(TriangleId);
		ExistingTriangles.Add(SortedKey(T.A, T.B, T.C));
		if (ExpectedSign == 0.0) ExpectedSign = Area2(T.A, T.B, T.C);
	}

	int32 MinPriority = MAX_int32;
	for (const FLandscapeMeshHeightmap& H : AllHeightmaps) MinPriority = FMath::Min(MinPriority, H.Priority);

	const bool bCDTSuccess = CDT.Triangulate([&](const TArray<FVector2d>&, const FIndex3i& T)
	{
		const FVector3d Centroid = (Mesh.GetVertex(T.A) + Mesh.GetVertex(T.B) + Mesh.GetVertex(T.C)) / 3.0;
		const FVector World = WorldToMesh.InverseTransformPosition(Centroid);
		return !IsPointCoveredByHigherOrEqualPriority(GetRectPoint(GlobalCoordinates, World), MinPriority, GlobalCoordinates, SelfWeak, SelfName);
	});

	if (!bCDTSuccess)
	{
		UE_LOG(LogLandscapeCombinator, Warning, TEXT("Constrained Delaunay triangulation failed in %s, the gaps between heightmaps are not filled."), *ActorLabel);
		return;
	}

	for (const FIndex3i& T : CDT.Triangles)
	{
		if (ExistingTriangles.Contains(SortedKey(T.A, T.B, T.C))) continue;

		const double Area = Area2(T.A, T.B, T.C);
		if (Area == 0.0) continue;

		if ((Area > 0.0) == (ExpectedSign > 0.0)) Mesh.AppendTriangle(T.A, T.B, T.C);
		else Mesh.AppendTriangle(T.A, T.C, T.B);
	}
}

bool ALandscapeMesh::RegenerateMesh(double SplitNormalsAngle, EGridSplitDirection SplitDirection, double ApronLength, double ApronExtraAngle)
{
	FLastMeshSettings Settings;
	Settings.bValid = true;
	Settings.SplitNormalsAngle = SplitNormalsAngle;
	Settings.SplitDirection = SplitDirection;
	Settings.ApronLength = ApronLength;
	Settings.ApronExtraAngle = ApronExtraAngle;
	return RegenerateMesh(Settings);
}

bool ALandscapeMesh::RegenerateMesh(const FLastMeshSettings& InSettings)
{
	return RegenerateMesh(this, InSettings);
}

bool ALandscapeMesh::RegenerateMesh(const TWeakObjectPtr<ALandscapeMesh>& WeakThis, const FLastMeshSettings& InSettings)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR(__FUNCTION__);

	FLastMeshSettings Settings = InSettings;
	Settings.bValid = true;

	TArray<FLandscapeMeshHeightmap> LocalHeightmaps;
	int64 ThisGeneration = 0;
	{
		FGCScopeGuard GCScope;
		ALandscapeMesh* StrongThis = WeakThis.Get();
		if (!IsValid(StrongThis)) return false;
		FScopeLock Lock(&StrongThis->HeightmapsLock);
		LocalHeightmaps = StrongThis->Heightmaps;
		ThisGeneration = StrongThis->MeshGenerationCounter.Increment();
	}

	if (LocalHeightmaps.IsEmpty() ||
		LocalHeightmaps.ContainsByPredicate([](const FLandscapeMeshHeightmap& H) { return H.Points.IsEmpty() || H.Width <= 0 || H.Height <= 0; }))
	{
		LCReporter::ShowError(LOCTEXT("NoHeightmap", "There is no heightmap in the Landscape Mesh, cannot generate"));
		return false;
	}

	{
		FGCScopeGuard GCScope;
		ALandscapeMesh* StrongThis = WeakThis.Get();
		if (!IsValid(StrongThis)) return false;
		FScopeLock Lock(&StrongThis->HeightmapsLock);
		StrongThis->LastSettings = Settings;
	}

	const bool bMultiHeightmap = LocalHeightmaps.Num() > 1;
	if (bMultiHeightmap) Settings.ApronLength = 0;

	FTransform WorldToMesh;
	TWeakObjectPtr<UGlobalCoordinates> WeakCoords;
	FName SelfName = NAME_None;
	FString ActorLabel;
	bool bGotTransform = Concurrency::RunOnGameThreadAndWait([&]() {
		if (!WeakThis.IsValid() || !IsValid(WeakThis->MeshComponent)) return false;
		UGlobalCoordinates* Coords = ALevelCoordinates::GetGlobalCoordinatesFor(WeakThis.Get(), false).Get();
		WeakCoords = Coords;
		SelfName = WeakThis->GetFName();
		ActorLabel = WeakThis->GetActorNameOrLabel();
		if (UGlobalCoordinates::IsSphere(Coords))
		{
			FVector2D Center(0, 0);
			for (const FLandscapeMeshHeightmap& Heightmap : LocalHeightmaps)
			{
				Center += FVector2D(Heightmap.Rect[0] + Heightmap.Rect[1], Heightmap.Rect[2] + Heightmap.Rect[3]) / 2;
			}
			Center /= LocalHeightmaps.Num();
			const FVector NewLocation = Coords->ToWorld(Center.X, Center.Y);
			if (WeakThis->GetWorld()->IsGameWorld()) WeakThis->MeshComponent->SetMobility(EComponentMobility::Movable);
			WeakThis->SetActorLocationAndRotation(NewLocation, Coords->Alignment(NewLocation));
		}
		WorldToMesh = WeakThis->MeshComponent->GetComponentTransform().Inverse();
		return true;
	});
	if (!bGotTransform) return false;

	FDynamicMesh3 NewMesh;
	TArray<TBitArray<>> Coverage;

	for (FLandscapeMeshHeightmap& H : LocalHeightmaps) EnsureGridData(H);
	{
		FGCScopeGuard GCScope;
		const UGlobalCoordinates* GlobalCoordinates = WeakCoords.Get();
		for (int32 HeightmapIndex = 0; HeightmapIndex < LocalHeightmaps.Num(); ++HeightmapIndex)
		{
			FLandscapeMeshGrid Grid(LocalHeightmaps[HeightmapIndex]);
			Grid.Covered = Coverage.Add_GetRef(ComputeCoverage(HeightmapIndex, LocalHeightmaps, GlobalCoordinates, WeakThis, SelfName));
			BuildGridForHeightmap(NewMesh, Grid, WorldToMesh, Settings.SplitDirection);
			BuildApronForHeightmap(NewMesh, Grid, WorldToMesh, Settings, GlobalCoordinates);
		}

		if (bMultiHeightmap) FillGapsWithCDT(NewMesh, WorldToMesh, LocalHeightmaps, GlobalCoordinates, WeakThis, SelfName, ActorLabel);
	}

	{
		TRACE_CPUPROFILER_EVENT_SCOPE_STR("ALandscapeMesh::RegenerateMesh::ComputeSplitNormals");
		NewMesh.EnableAttributes();
		FDynamicMeshNormalOverlay* NormalOverlay = NewMesh.Attributes()->PrimaryNormals();
		FMeshNormals::InitializeOverlayTopologyFromOpeningAngle(&NewMesh, NormalOverlay, Settings.SplitNormalsAngle > 0.0 ? Settings.SplitNormalsAngle : 15.0);
		FMeshNormals::QuickRecomputeOverlayNormals(NewMesh);
	}

	TSharedPtr<FDynamicMesh3, ESPMode::ThreadSafe> NewMeshPtr =
		MakeShared<FDynamicMesh3, ESPMode::ThreadSafe>(MoveTemp(NewMesh));

	bool bSuperseded = false;
	bool bCommitted = Concurrency::RunOnGameThreadThrottledAndWait([WeakThis, NewMeshPtr, Coverage = MoveTemp(Coverage), ThisGeneration, &bSuperseded]() mutable
	{
		TRACE_CPUPROFILER_EVENT_SCOPE_STR("ALandscapeMesh::RegenerateMesh::CommitMeshOnGameThread");

		ALandscapeMesh* StrongThis = WeakThis.Get();
		if (!IsValid(StrongThis) || !IsValid(StrongThis->MeshComponent) || !IsValid(StrongThis->MeshComponent->GetDynamicMesh()))
			return false;

		if (StrongThis->MeshGenerationCounter.GetValue() != ThisGeneration)
		{
			bSuperseded = true;
			return false;
		}

		StrongThis->Modify();
		StrongThis->MeshComponent->Modify();
		StrongThis->bHasCookedCollisionThisSession = true;
		{
			FScopeLock Lock(&StrongThis->HeightmapsLock);
			StrongThis->BuiltCoverage = MoveTemp(Coverage);
		}
		Swap(StrongThis->MeshComponent->GetDynamicMesh()->GetMeshRef(), *NewMeshPtr);
		{
			TRACE_CPUPROFILER_EVENT_SCOPE_STR("ALandscapeMesh::RegenerateMesh::NotifyMeshUpdated");
			StrongThis->MeshComponent->NotifyMeshUpdated();
		}
		StrongThis->MeshComponent->MarkPackageDirty();

		return true;
	});

	if (!bCommitted) return bSuperseded;

	return CookCollisionFromCurrentMesh(WeakThis);
}

void ALandscapeMesh::Unregister(ALandscapeMesh* Mesh, bool bRestoreCropped)
{
	const TWeakObjectPtr<ALandscapeMesh> WeakMesh(Mesh);
	TArray<FRegisteredHeightmap> Removed;
	TArray<TWeakObjectPtr<ALandscapeMesh>> ToRestore;

	{
		FScopeLock Lock(&RegistryLock);

		if (Mesh)
		{
			for (const FRegisteredHeightmap& Entry : GRegisteredHeightmaps)
			{
				if (Entry.Mesh.HasSameIndexAndSerialNumber(WeakMesh)) Removed.Add(Entry);
			}
		}

		GRegisteredHeightmaps.RemoveAll([&WeakMesh](const FRegisteredHeightmap& Entry) {
			return !Entry.Mesh.IsValid(false, true) || Entry.Mesh.HasSameIndexAndSerialNumber(WeakMesh);
		});

		if (bRestoreCropped) CollectMeshesCroppedBy(Removed, WeakMesh, ToRestore);
	}

	if (!ToRestore.IsEmpty()) RegenerateWithOwnSettings(ToRestore, FLastMeshSettings(), true);
}

#undef LOCTEXT_NAMESPACE
