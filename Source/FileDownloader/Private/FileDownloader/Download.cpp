// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "FileDownloader/Download.h"
#include "FileDownloader/LogFileDownloader.h"
#include "FileDownloader/FileDownloaderStyle.h"

#include "ConcurrencyHelpers/Concurrency.h"
#include "ConcurrencyHelpers/ConcurrencySettings.h"
#include "ConcurrencyHelpers/LCReporter.h"

#include "Http.h"
#include "Containers/Ticker.h"
#include "HAL/Event.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformFileManager.h"
#include "Misc/EngineVersionComparison.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Widgets/Notifications/SProgressBar.h"
#include "Widgets/SWindow.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Text/STextBlock.h"
#include "Framework/Application/SlateApplication.h"

#include <atomic>

#define LOCTEXT_NAMESPACE "FLandscapeCombinatorModule"

TMap<FString, int64> ExpectedSizeCache;
FCriticalSection ExpectedSizeCacheLock;

static TSharedRef<FCriticalSection> GetFileLock(const FString& File)
{
	static FCriticalSection FileLocksLock;
	static TMap<FString, TWeakPtr<FCriticalSection>> FileLocks;

	FScopeLock Lock(&FileLocksLock);
	for (auto It = FileLocks.CreateIterator(); It; ++It)
	{
		if (!It.Value().IsValid()) It.RemoveCurrent();
	}

	TSharedPtr<FCriticalSection> FileLock = FileLocks.FindRef(File).Pin();
	if (!FileLock)
	{
		FileLock = MakeShared<FCriticalSection>();
		FileLocks.Add(File, FileLock);
	}
	return FileLock.ToSharedRef();
}

static bool FindExpectedSize(const FString& URL, int64& OutExpectedSize)
{
	FScopeLock Lock(&ExpectedSizeCacheLock);
	if (const int64* Size = ExpectedSizeCache.Find(URL))
	{
		OutExpectedSize = *Size;
		return true;
	}
	return false;
}

struct FDownloadProgress
{
	explicit FDownloadProgress(bool bInInteractive) : bInteractive(bInInteractive) {}

	const bool bInteractive;
	std::atomic<int64> Received { 0 };
	std::atomic<bool> bFinished { false };
	std::atomic<bool> bCancelled { false };
};

static bool IsDownloadCancelled(const FDownloadProgress& Progress)
{
	return IsEngineExitRequested() || Progress.bCancelled || (!Progress.bInteractive && Concurrency::IsCancelRequested());
}

#if WITH_EDITOR

static FString Shorten(const FString& Input)
{
	return Input.Len() > 83 ? Input.Left(40) + "..." + Input.Right(40) : Input;
}

static void ShowProgressWindow(const FString& URL, const FString& File, int64 ExpectedSize, const TSharedRef<FDownloadProgress>& Progress)
{
	ExecuteOnGameThread(TEXT("Download::ShowProgressWindow"), [URL, File, ExpectedSize, Progress]()
	{
		if (Progress->bFinished || !FSlateApplication::IsInitialized()) return;

		TSharedRef<SWindow> Window = SNew(SWindow)
			.SizingRule(ESizingRule::Autosized)
			.AutoCenter(EAutoCenter::PrimaryWorkArea)
			.Title(LOCTEXT("DownloadProgress", "Download Progress"))
			[
				SNew(SBox).Padding(FMargin(30, 30, 30, 30))
				[
					SNew(SVerticalBox)
					+ SVerticalBox::Slot().AutoHeight()
					[
						SNew(STextBlock).Text(
							FText::Format(
								LOCTEXT("DowloadingURL", "Dowloading {0} to {1}."),
								FText::FromString(Shorten(URL)),
								FText::FromString(Shorten(File))
							)
						).Font(FFileDownloaderStyle::RegularFont())
					]
					+ SVerticalBox::Slot().AutoHeight().Padding(FMargin(0, 0, 0, 20))
					[
						SNew(SProgressBar)
						.Percent_Lambda([Progress, ExpectedSize]() -> TOptional<float>
						{
							if (ExpectedSize <= 0) return {};
							return static_cast<float>(static_cast<double>(Progress->Received) / ExpectedSize);
						})
					]
					+ SVerticalBox::Slot().AutoHeight().HAlign(EHorizontalAlignment::HAlign_Center)
					[
						SNew(SButton)
						.OnClicked_Lambda([Progress]()
						{
							Progress->bCancelled = true;
							return FReply::Handled();
						})
						[
							SNew(STextBlock).Font(FFileDownloaderStyle::RegularFont()).Text(FText::FromString(" Cancel "))
						]
					]
				]
			];

		Window->SetOnWindowClosed(FOnWindowClosed::CreateLambda([Progress](const TSharedRef<SWindow>&) { Progress->bCancelled = true; }));
		FSlateApplication::Get().AddWindow(Window);

		FTSTicker::GetCoreTicker().AddTicker(TEXT("Download::CloseProgressWindow"), 0.1f,
			[WeakWindow = TWeakPtr<SWindow>(Window), Progress](float)
			{
				const TSharedPtr<SWindow> OpenWindow = WeakWindow.Pin();
				if (!OpenWindow) return false;
				if (!Progress->bFinished) return true;
				OpenWindow->RequestDestroyWindow();
				return false;
			}
		);
	});
}

#endif

static FHttpResponsePtr RequestAndWait(const FString& Verb, const FString& URL, float TimeoutSeconds, const TSharedRef<FDownloadProgress>& Progress)
{
	TSharedRef<IHttpRequest> Request = FHttpModule::Get().CreateRequest();
	Request->SetURL(URL);
	Request->SetVerb(Verb);
	Request->SetHeader("User-Agent", "X-UnrealEngine-Agent");
	Request->SetDelegateThreadPolicy(EHttpRequestDelegateThreadPolicy::CompleteOnHttpThread);

#if UE_VERSION_OLDER_THAN(5, 4, 0)
	Request->OnRequestProgress().BindLambda([Progress](FHttpRequestPtr, int32, int32 Received)
#else
	Request->OnRequestProgress64().BindLambda([Progress](FHttpRequestPtr, uint64, uint64 Received)
#endif
	{
		Progress->Received = Received;
	});

	FSharedEventRef Completed;
	Request->OnProcessRequestComplete().BindLambda([Completed](FHttpRequestPtr, FHttpResponsePtr, bool) { Completed->Trigger(); });
	Request->ProcessRequest();

	const double StartTime = FPlatformTime::Seconds();
	while (!Completed->Wait(100))
	{
		if (IsDownloadCancelled(*Progress) || FPlatformTime::Seconds() - StartTime > TimeoutSeconds)
		{
			Request->CancelRequest();
			return nullptr;
		}
	}

	if (Request->GetStatus() != EHttpRequestStatus::Succeeded) return nullptr;
	return Request->GetResponse();
}

static bool IsResponseOk(const FHttpResponsePtr& Response)
{
	return Response.IsValid() && EHttpResponseCodes::IsOk(Response->GetResponseCode());
}

static bool SaveResponse(const FString& URL, const FString& File, const FHttpResponsePtr& Response)
{
	if (!IsResponseOk(Response))
	{
		UE_LOG(LogFileDownloader, Error, TEXT("Error while downloading '%s' to '%s'"), *URL, *File);
		if (Response)
		{
			UE_LOG(LogFileDownloader, Error, TEXT("Request was not successful. Error %d."), Response->GetResponseCode());
		}
		return false;
	}

	if (!FFileHelper::SaveArrayToFile(Response->GetContent(), *File))
	{
		UE_LOG(LogFileDownloader, Error, TEXT("Error while saving '%s' to '%s'"), *URL, *File);
		return false;
	}

	Download::AddExpectedSize(URL, Response->GetContent().Num());
	UE_LOG(LogFileDownloader, Log, TEXT("Finished downloading '%s' to '%s'"), *URL, *File);
	return true;
}

bool Download::SynchronousFromURL(const FString& URL, const FString& File, bool bProgress, bool* bOutMissing)
{
	if (IsInGameThread())
	{
		LCReporter::ShowError(
			LOCTEXT("Download::SynchronousFromURL", "Synchronous download must be run on a background thread.")
		);
		return false;
	}

	UE_LOG(LogFileDownloader, Log, TEXT("Downloading '%s' to '%s'"), *URL, *File);

	const TSharedRef<FCriticalSection> FileLock = GetFileLock(File);
	FScopeLock Lock(&FileLock.Get());

	const TSharedRef<FDownloadProgress> Progress = MakeShared<FDownloadProgress>(bProgress);

	int64 ExpectedSize = 0;
	if (FindExpectedSize(URL, ExpectedSize))
	{
		UE_LOG(LogFileDownloader, Log, TEXT("Cache says expected size for '%s' is '%lld'"), *URL, ExpectedSize);
	}
	else
	{
		UE_LOG(LogFileDownloader, Log, TEXT("No size is cached for '%s'"), *URL);

		const float TimeoutSeconds = GetDefault<UConcurrencySettings>()->ContentLengthTimeoutSeconds;
		UE_LOG(LogFileDownloader, Log, TEXT("Waiting for Content-Length request to complete (%.0fs timeout)"), TimeoutSeconds);
		const FHttpResponsePtr Response = RequestAndWait("HEAD", URL, TimeoutSeconds, Progress);
		UE_LOG(LogFileDownloader, Log, TEXT("Finished waiting for Content-Length request to complete"));

		if (IsResponseOk(Response)) ExpectedSize = FCString::Atoi64(*Response->GetHeader("Content-Length"));
	}

	if (IsDownloadCancelled(*Progress)) return false;

	if (ExpectedSize != 0 && IFileManager::Get().FileSize(*File) == ExpectedSize)
	{
		UE_LOG(LogFileDownloader, Log, TEXT("File already exists with the correct size, skipping download of '%s' to '%s' "), *URL, *File);
		return true;
	}

#if WITH_EDITOR
	ON_SCOPE_EXIT { Progress->bFinished = true; };
	if (bProgress) ShowProgressWindow(URL, File, ExpectedSize, Progress);
#endif

	const float TimeoutSeconds = GetDefault<UConcurrencySettings>()->DownloadTimeoutSeconds;
	UE_LOG(LogFileDownloader, Log, TEXT("Waiting for download to complete (%.0fs timeout)"), TimeoutSeconds);
	const FHttpResponsePtr Response = RequestAndWait("GET", URL, TimeoutSeconds, Progress);
	UE_LOG(LogFileDownloader, Log, TEXT("Finished waiting for download to complete"));

	if (bOutMissing) *bOutMissing = Response && Response->GetResponseCode() == EHttpResponseCodes::NotFound;

	return SaveResponse(URL, File, Response);
}

TArray<FString> Download::DownloadManyAndWait(TArray<FString> URLs, FString Directory)
{
	TArray<FString> Files;
	for (auto& URL : URLs)
	{
		TArray<FString> Elements;
		int NumElements = URL.ParseIntoArray(Elements, TEXT("/"), true);

		if (NumElements == 0)
		{
			LCReporter::ShowError(
				FText::Format(
					LOCTEXT("Download::DownloadMany", "URL could not be parsed to extract a file name: {0}"),
					FText::FromString(URL)
				)
			);
			return TArray<FString>();
		}

		FString FileName = Elements[NumElements - 1];
		FString CleanFileName = FPaths::GetCleanFilename(FileName);
		
		FString File = FPaths::Combine(Directory, FPaths::GetCleanFilename(FileName));
		Files.Add(File);
	}

	return DownloadManyAndWait(URLs, Files);
}

TArray<FString> Download::DownloadManyAndWait(TArray<FString> URLs, TArray<FString> Files)
{
	if (Concurrency::RunManyAndWait(
		true,
		URLs.Num(),
		[URLs, Files](int i)
		{
			return Download::SynchronousFromURL(URLs[i], Files[i]);
		}
	))
	{
		return Files;
	}
	else
	{
		return TArray<FString>();
	}
}

void Download::AddExpectedSize(FString URL, int64 ExpectedSize)
{
	FScopeLock Lock(&ExpectedSizeCacheLock);
	if (!ExpectedSizeCache.Contains(URL))
	{
		ExpectedSizeCache.Add(URL, ExpectedSize);
		SaveExpectedSizeCache();
	}
}

FString Download::ExpectedSizeCacheFile()
{
	IPlatformFile::GetPlatformPhysical().CreateDirectory(*FPaths::ProjectSavedDir());
	return FPaths::Combine(FPaths::ProjectSavedDir(), "ExpectedSizeCache64"); 
}

void Download::LoadExpectedSizeCache()
{
	FString CacheFile = ExpectedSizeCacheFile();
	//UE_LOG(LogFileDownloader, Log, TEXT("Loading expected size cache from '%s'"), *CacheFile);
		
	TUniquePtr<FArchive> FileReader(IFileManager::Get().CreateFileReader(*CacheFile));
	if (FileReader)
	{
		FScopeLock Lock(&ExpectedSizeCacheLock);
		*FileReader << ExpectedSizeCache;
		FileReader->Close();
	}
}

void Download::SaveExpectedSizeCache()
{
	FString CacheFile = ExpectedSizeCacheFile();
	//UE_LOG(LogFileDownloader, Log, TEXT("Saving expected size cache to '%s'"), *CacheFile);
	TUniquePtr<FArchive> FileWriter(IFileManager::Get().CreateFileWriter(*CacheFile));
	if (FileWriter)
	{
		FScopeLock Lock(&ExpectedSizeCacheLock);
		*FileWriter << ExpectedSizeCache;
		if (FileWriter->Close()) return;
	}

	UE_LOG(LogFileDownloader, Error, TEXT("Failed to save expected size cache to '%s'"), *CacheFile);
}

#undef LOCTEXT_NAMESPACE
