"""Set Finder positions on the actual volume, without Finder or Apple Events."""
import argparse
from pathlib import Path

from ds_store import DSStore
from mac_alias import Alias


BACKGROUND = '.background.tiff'
ICONS = {'Farlink.app': (140, 220), 'Applications': (480, 220)}
BOUNDS = '{{160, 140}, {620, 420}}'


def write_layout(root):
    alias = Alias.for_file(str(root / BACKGROUND))
    with DSStore.open(str(root / '.DS_Store'), 'w+') as store:
        view = store['.']
        view['vSrn'] = ('long', 1)
        view['icvl'] = (b'type', 'icnv')
        view['bwsp'] = dict(WindowBounds=BOUNDS, ShowToolbar=False, ShowSidebar=False,
                            ShowPathbar=False, ShowStatusBar=False, ShowTabView=False,
                            ContainerShowSidebar=False, PreviewPaneVisibility=False)
        view['icvp'] = dict(viewOptionsVersion=1, iconSize=128., textSize=15.,
                            labelOnBottom=True, showItemInfo=False, showIconPreview=False,
                            gridOffsetX=0., gridOffsetY=0., gridSpacing=54., arrangeBy='none',
                            scrollPositionX=0., scrollPositionY=0., backgroundColorRed=1., backgroundColorGreen=1., backgroundColorBlue=1., backgroundType=2,
                            backgroundImageAlias=alias.to_bytes())
        for name, pos in ICONS.items():
            store[name]['Iloc'] = pos


def verify_layout(root):
    if not (root / 'Farlink.app/Contents/Info.plist').is_file():
        raise ValueError('Missing Farlink.app')
    if (root / 'Applications').readlink() != Path('/Applications'):
        raise ValueError('Invalid Applications link')
    with DSStore.open(str(root / '.DS_Store'), 'r') as store:
        prefs = store['.']['icvp']
        alias = Alias.from_bytes(prefs['backgroundImageAlias'])
        if (not (root / BACKGROUND).is_file() or alias.target.filename != BACKGROUND or
                prefs['backgroundType'] != 2 or prefs['iconSize'] != 128 or
                store['.']['bwsp']['WindowBounds'] != BOUNDS):
            raise ValueError('Incorrect Finder view or background')
        for name, pos in ICONS.items():
            if store[name]['Iloc'] != pos:
                raise ValueError(f'Incorrect Finder position for {name}')
    print('Farlink Finder layout verified (620 x 420, 128pt)')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('volume', type=Path)
    parser.add_argument('--verify', action='store_true')
    args = parser.parse_args()
    if not args.verify:
        write_layout(args.volume)
    verify_layout(args.volume)
