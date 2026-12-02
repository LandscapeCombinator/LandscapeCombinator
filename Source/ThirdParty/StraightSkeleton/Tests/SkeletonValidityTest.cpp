#include "pch.h"
#include "CppUnitTest.h"
#include <random>
#include "SkeletonValidity.h"

using namespace Microsoft::VisualStudio::CppUnitTestFramework;
using namespace SkeletonValidity;

namespace SkeletonValidityTest
{
	TEST_CLASS(SkeletonValidityTest)
	{
		static double Uniform(std::mt19937& random, double min, double max)
		{
			return min + (max - min) * (random() / 4294967296.0);
		}

		static int Integer(std::mt19937& random, int min, int max)
		{
			return min + static_cast<int>(random() % static_cast<unsigned>(max - min + 1));
		}

		static Polygon Star(std::mt19937& random, int count)
		{
			Polygon polygon;
			for (int i = 0; i < count; i++)
			{
				const double angle = 6.283185307179586 * (i + Uniform(random, 0, 0.9)) / count;
				const double radius = Uniform(random, 300, 1000);
				polygon.emplace_back(radius * std::cos(angle), radius * std::sin(angle));
			}
			return polygon;
		}

		static Polygon Skyline(std::mt19937& random, int columns)
		{
			Polygon polygon = { Vector2d(columns * 100.0, 0), Vector2d(0, 0) };
			int previous = 0;
			for (int column = 0; column < columns; column++)
			{
				const int height = Integer(random, 1, 6) * 100;
				if (height != previous)
					polygon.emplace_back(column * 100.0, height);
				polygon.emplace_back((column + 1) * 100.0, height);
				previous = height;
			}
			return polygon;
		}

		static Polygon Perturb(std::mt19937& random, Polygon polygon, double amount)
		{
			for (Vector2d& point : polygon)
			{
				point.X += Uniform(random, -amount, amount);
				point.Y += Uniform(random, -amount, amount);
			}
			return polygon;
		}

		static Polygon Rectangle(double x0, double y0, double x1, double y1)
		{
			return { Vector2d(x0, y0), Vector2d(x1, y0), Vector2d(x1, y1), Vector2d(x0, y1) };
		}

		static void Expect(const Report& report)
		{
			Assert::AreEqual(0, report.Invalid, report.Message().c_str());
		}

		static void CheckJitter(int exponent)
		{
			std::mt19937 random(1000 + exponent);
			const double amount = std::pow(10.0, exponent);
			Report report;
			for (int i = 0; i < 3000; i++)
				report.Add(Perturb(random, Skyline(random, Integer(random, 2, 12)), amount));
			Expect(report);
		}

	public:
		TEST_METHOD(Stars)
		{
			std::mt19937 random(1);
			Report report;
			for (int i = 0; i < 2000; i++)
				report.Add(Star(random, Integer(random, 4, 40)));
			Expect(report);
		}

		TEST_METHOD(Skylines)
		{
			std::mt19937 random(2);
			Report report;
			for (int i = 0; i < 2000; i++)
				report.Add(Skyline(random, Integer(random, 2, 12)));
			Expect(report);
		}

		TEST_METHOD(TiltedSkylines)
		{
			std::mt19937 random(3);
			Report report;
			for (int i = 0; i < 2000; i++)
			{
				Polygon polygon = Skyline(random, Integer(random, 2, 12));
				const double angle = Uniform(random, 0, 6.283185307179586);
				for (Vector2d& point : polygon)
					point = Vector2d(point.X * std::cos(angle) - point.Y * std::sin(angle) + 1e5, point.X * std::sin(angle) + point.Y * std::cos(angle) - 2e5);
				report.Add(polygon);
			}
			Expect(report);
		}

		TEST_METHOD(Holes)
		{
			std::mt19937 random(4);
			Report report;
			for (int i = 0; i < 500; i++)
			{
				const int cells = Integer(random, 2, 6);
				std::vector<Polygon> holes;
				for (int x = 0; x < cells; x++)
					for (int y = 0; y < cells; y++)
						if (random() % 2)
						{
							const double margin = Integer(random, 10, 40);
							const Polygon hole = Rectangle(x * 100 + margin, y * 100 + margin, (x + 1) * 100 - margin, (y + 1) * 100 - margin);
							holes.push_back(i % 2 ? Perturb(random, hole, 1e-3) : hole);
						}
				report.Add(Rectangle(0, 0, cells * 100.0, cells * 100.0), holes);
			}
			Expect(report);
		}

		TEST_METHOD(Degenerate)
		{
			Report report;
			report.Add({ Vector2d(0, 0), Vector2d(600, 0), Vector2d(600, 300), Vector2d(900, 300), Vector2d(900, 1300), Vector2d(-100, 1300), Vector2d(-100, 300), Vector2d(0, 300) });
			report.Add({ Vector2d(0, 0), Vector2d(1000, 0), Vector2d(1000, 400), Vector2d(700, 400), Vector2d(500, 600), Vector2d(300, 400), Vector2d(0, 400) });
			report.Add(Rectangle(0, 0, 1000, 1000));
			report.Add(Rectangle(0, 0, 1000, 300));
			Expect(report);
		}

		TEST_METHOD(Jitter1e1) { CheckJitter(1); }
		TEST_METHOD(Jitter1e0) { CheckJitter(0); }
		TEST_METHOD(Jitter1em1) { CheckJitter(-1); }
		TEST_METHOD(Jitter1em2) { CheckJitter(-2); }
		TEST_METHOD(Jitter1em3) { CheckJitter(-3); }
		TEST_METHOD(Jitter1em4) { CheckJitter(-4); }
		TEST_METHOD(Jitter1em5) { CheckJitter(-5); }
		TEST_METHOD(Jitter1em6) { CheckJitter(-6); }
		TEST_METHOD(Jitter1em7) { CheckJitter(-7); }
		TEST_METHOD(Jitter1em8) { CheckJitter(-8); }
		TEST_METHOD(Jitter1em9) { CheckJitter(-9); }
		TEST_METHOD(Jitter1em10) { CheckJitter(-10); }
		TEST_METHOD(Jitter1em11) { CheckJitter(-11); }
		TEST_METHOD(Jitter1em12) { CheckJitter(-12); }
	};
}
