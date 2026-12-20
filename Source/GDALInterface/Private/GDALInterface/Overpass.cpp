// Copyright 2023-2027 LandscapeCombinator. All Rights Reserved.

#include "GDALInterface/Overpass.h"

namespace
{
	TArray<FString> SplitShortQueryStatements(const FString& ShortQuery)
	{
		TArray<FString> Result;
		FString Current;
		TCHAR Quote = 0;
		for (int32 i = 0; i < ShortQuery.Len(); ++i)
		{
			const TCHAR C = ShortQuery[i];
			if (Quote != 0)
			{
				Current.AppendChar(C);
				if (C == TEXT('\\') && i + 1 < ShortQuery.Len()) Current.AppendChar(ShortQuery[++i]);
				else if (C == Quote) Quote = 0;
			}
			else if (C == TEXT('"') || C == TEXT('\''))
			{
				Quote = C;
				Current.AppendChar(C);
			}
			else if (C == TEXT(';'))
			{
				Current.TrimStartAndEndInline();
				if (!Current.IsEmpty()) Result.Add(MoveTemp(Current));
				Current.Reset();
			}
			else if (C == TEXT('\r') || C == TEXT('\n'))
			{
				Current.AppendChar(TEXT(' '));
			}
			else
			{
				Current.AppendChar(C);
			}
		}
		Current.TrimStartAndEndInline();
		if (!Current.IsEmpty()) Result.Add(MoveTemp(Current));
		return Result;
	}
}

FString Overpass::QueryFromShortQuery(const FString& OverpassServer, double South, double West, double North, double East, const FString& ShortQuery, bool bIncludeEnclosingAreas)
{
	if (!bIncludeEnclosingAreas)
	{
		return FString::Format(TEXT("{0}?data=%5Bbbox%3A{1}%2C{2}%2C{3}%2C{4}%5D%3B%28{5}%29%3B%28%2E%5F%3B%3E%3B%29%3Bout%3B%0A"),
			{ OverpassServer, South, West, North, East, ShortQuery });
	}

	const FString Box = FString::Format(TEXT("%28{0}%2C{1}%2C{2}%2C{3}%29"), { South, West, North, East });
	FString Union;
	for (const FString& Statement : SplitShortQueryStatements(ShortQuery))
	{
		Union += Statement + Box + TEXT("%3B") + Statement + TEXT("%28pivot%2Eenclosing%29%3B");
	}

	return FString::Format(TEXT("{0}?data=is_in%28{1}%2C{2}%29%2D%3E%2Eenclosing%3B%28{3}%29%3B%28%2E%5F%3B%3E%3B%29%3Bout%3B%0A"),
		{ OverpassServer, (South + North) * 0.5, (West + East) * 0.5, Union });
}
