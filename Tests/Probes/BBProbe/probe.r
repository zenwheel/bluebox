/* BBProbe's own resources.  Only a deterministic 'ICON' (128) -- a hollow
 * 32x32 box -- so PlotIcon has one icon whose bits never change across System
 * versions, as a control beside the system stop/note/caution icons.  The
 * DrawPicture cases build their picture at run time (OpenPicture), so no
 * 'PICT' is embedded here. */
#include "Icons.r"

resource 'ICON' (128) {
	$"FFFFFFFF"
	$"80000001" $"80000001" $"80000001" $"80000001" $"80000001"
	$"80000001" $"80000001" $"80000001" $"80000001" $"80000001"
	$"80000001" $"80000001" $"80000001" $"80000001" $"80000001"
	$"80000001" $"80000001" $"80000001" $"80000001" $"80000001"
	$"80000001" $"80000001" $"80000001" $"80000001" $"80000001"
	$"80000001" $"80000001" $"80000001" $"80000001" $"80000001"
	$"FFFFFFFF"
};
