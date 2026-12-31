#pragma once

namespace McpHypertubePorts
{
	enum class EPortKind { Other, Support, Travel };

	inline EPortKind PortKind(bool bHyperConnector, bool bHyperSupport, bool bSnapOnly)
	{
		if (bSnapOnly) return bHyperSupport ? EPortKind::Support : EPortKind::Other;
		return bHyperConnector ? EPortKind::Travel : EPortKind::Other;
	}

	// A support and the tube end it holds can have slightly different socket origins.
	inline bool IsSameSocket(double DistanceSquaredCm)
	{
		return DistanceSquaredCm <= 5.0 * 5.0;
	}
}
