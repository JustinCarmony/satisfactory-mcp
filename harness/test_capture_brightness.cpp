#include "../Source/SatisfactoryMCP/Private/McpCaptureBrightness.h"

#include <cassert>

int main()
{
	using namespace McpCaptureBrightness;

	struct FCase { int Median; int UpperQuartile; bool Dark; };
	const FCase Cases[] = {
		{10, 32, true}, {56, 94, true}, {57, 94, false},
		{56, 95, false}, {18, 160, false}, {115, 173, false},
	};
	for (const auto& Case : Cases)
		assert(IsDark(Case.Median, Case.UpperQuartile) == Case.Dark);

	for (int Median : {0, 12, 30, 56})
	{
		assert(LiftShadow(0, Median) == 0);
		assert(LiftShadow(24, Median) > 24);
		assert(LiftShadow(224, Median) == 224);
		assert(LiftShadow(255, Median) == 255);
		for (int Channel = 1; Channel < 256; ++Channel)
			assert(LiftShadow(Channel, Median) >= LiftShadow(Channel - 1, Median));
	}
}
