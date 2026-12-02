#include "pch.h"
#include "CppUnitTest.h"
#include <cstdlib>
#include <fstream>
#include <sstream>
#include "SkeletonValidity.h"

using namespace Microsoft::VisualStudio::CppUnitTestFramework;
using namespace SkeletonValidity;

namespace PolygonFileTest
{
	TEST_CLASS(PolygonFileTest)
	{
	public:
		TEST_METHOD(PolygonFile)
		{
			char* path = nullptr;
			size_t length = 0;
			if (_dupenv_s(&path, &length, "STRAIGHTSKELETON_POLYGONS") || !path)
			{
				Logger::WriteMessage("STRAIGHTSKELETON_POLYGONS is not set: no polygon file to check");
				return;
			}
			std::ifstream file(path);
			free(path);
			Assert::IsTrue(file.is_open(), L"Cannot open the STRAIGHTSKELETON_POLYGONS file");

			Report report;
			for (std::string line; std::getline(file, line);)
			{
				std::istringstream values(line);
				std::string id;
				size_t count = 0;
				values >> id >> count;
				Polygon polygon;
				for (size_t i = 0; i < count; i++)
				{
					double x = 0;
					double y = 0;
					values >> x >> y;
					polygon.emplace_back(x, y);
				}
				report.Add(polygon);
			}
			Assert::IsTrue(report.Count > 0, L"The STRAIGHTSKELETON_POLYGONS file has no polygon");
			Assert::AreEqual(0, report.Invalid, report.Message().c_str());
		}
	};
}
