/* SPDX-License-Identifier: GPL-3.0-or-later
 * Menu background for the low-memory build. Stock mainui skips the artwork and
 * clears the menu to gray, because it would keep every tile at full size (the
 * 2023 layout is 3840x1600 in 105 tiles). Filter the visible 4:3 part into one
 * screen-sized picture instead and keep only that. Tiles are read one at a
 * time, so the peak is the accumulator plus one tile.
 * Any missing or unexpected tile leaves the gray background in place. */
/* The GPU takes power-of-two textures only; the picture sits unscaled in the
 * corner of one, so it maps pixel for pixel to the screen. */
enum { HLP_BG_W = 320, HLP_BG_H = 240, HLP_BG_TEX_W = 512, HLP_BG_TEX_H = 256 };

struct hlp_bg_t
{
	uint32_t *sum;			// BGR per screen pixel, weights total width * height
	int skip;			// use every skip-th source row and column
	int left, width, height;	// visible part of the layout, in used rows and columns
	uint32_t covered;
};

/* Add one uncompressed 24/32-bit tile, bottom row first whatever its descriptor
 * says (stock loads these PIC_NOFLIP_TGA, which ignores the origin bit).
 * In units of 1/(width*320) a source column covers [x*320,(x+1)*320) and a
 * screen column covers [d*width,(d+1)*width); rows work the same way. */
static bool HLP_AddBackgroundTile( hlp_bg_t *bg, const byte *tga, int size, int left, int top )
{
	if( size < 18 || tga[1] || tga[2] != 2 || ( tga[16] != 24 && tga[16] != 32 ))
		return false;
	int tw = tga[12] | tga[13] << 8, th = tga[14] | tga[15] << 8, step = tga[16] / 8;
	if( !tw || !th || left < 0 || top < 0 || size - 18 - tga[0] < tw * th * step ||
		( tw | th | left | top ) % bg->skip )
		return false;
	const int pitch = tw * step * bg->skip;
	step *= bg->skip;
	tw /= bg->skip; th /= bg->skip; left /= bg->skip; top /= bg->skip;
	if( top + th > bg->height )
		return false;

	const int x0 = Q_max( 0, bg->left - left ), x1 = Q_min( tw, bg->left + bg->width - left );
	if( x0 >= x1 )
		return true;
	bg->covered += ( x1 - x0 ) * th;

	uint32_t row[HLP_BG_W * 3];
	const int first = ( left + x0 - bg->left ) * HLP_BG_W / bg->width;
	for( int y = 0; y < th; y++ )
	{
		const byte *p = tga + 18 + tga[0] + ( th - 1 - y ) * pitch + x0 * step;
		int at = ( left + x0 - bg->left ) * HLP_BG_W, next = ( first + 1 ) * bg->width;
		uint32_t *d = row, b = 0, g = 0, r = 0;
		for( int x = x0; x < x1; x++, p += step )
		{
			at += HLP_BG_W;
			uint32_t w = HLP_BG_W;
			if( at >= next ) // never spans more than two screen columns
			{
				w = at - next;
				d[0] = b + p[0] * ( HLP_BG_W - w );
				d[1] = g + p[1] * ( HLP_BG_W - w );
				d[2] = r + p[2] * ( HLP_BG_W - w );
				d += 3;
				next += bg->width;
				b = g = r = 0;
			}
			b += p[0] * w;
			g += p[1] * w;
			r += p[2] * w;
		}
		int count = d - row;
		if( first * 3 + count < HLP_BG_W * 3 )
		{
			d[0] = b; d[1] = g; d[2] = r;
			count += 3;
		}
		const int y0 = ( top + y ) * HLP_BG_H, y1 = y0 + HLP_BG_H;
		for( int dy = y0 / bg->height; dy * bg->height < y1; dy++ )
		{
			const uint32_t wy = Q_min( y1, ( dy + 1 ) * bg->height ) - Q_max( y0, dy * bg->height );
			uint32_t *s = bg->sum + ( dy * HLP_BG_W + first ) * 3;
			for( int i = 0; i < count; i++ )
				s[i] += row[i] * wy;
		}
	}
	return true;
}

static HIMAGE HLP_LoadMenuBackground( const char *layout )
{
	char *afile = (char *)EngFuncs::COM_LoadFile( layout );
	if( !afile )
		return 0;

	static const byte header[18] = { 0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0,
		HLP_BG_TEX_W & 255, HLP_BG_TEX_W >> 8, HLP_BG_TEX_H & 255, HLP_BG_TEX_H >> 8, 24, 0x20 }; // top row first
	struct { char name[64]; int x, y; } tile[2];
	char token[256];
	hlp_bg_t bg = {};
	HIMAGE image = 0;
	bool okay = false;
	char *pfile = EngFuncs::COM_ParseFile( afile, token, sizeof( token ));

	if( pfile && !strcmp( token, "resolution" ) &&
		( pfile = EngFuncs::COM_ParseFile( pfile, token, sizeof( token ))))
	{
		bg.width = atoi( token );
		if(( pfile = EngFuncs::COM_ParseFile( pfile, token, sizeof( token ))))
			bg.height = atoi( token );
	}
	// Bounds keep every sum (255.5 * width * height) inside 32 bits.
	if( pfile && bg.width >= HLP_BG_W && bg.height >= HLP_BG_H && bg.width <= 4096 && bg.height <= 4096 )
	{
		// Three samples a screen pixel each way are plenty for a backdrop and
		// keep the 2023 artwork from adding a second to every start.
		bg.skip = Q_min( bg.width / HLP_BG_W, bg.height / HLP_BG_H ) / 3;
		if( bg.skip < 2 )
			bg.skip = 1;
		else bg.skip = 2; // the shipped tile sizes and offsets are even
		bg.width /= bg.skip;
		bg.height /= bg.skip;
		// Wider than the screen: show the center, like the stock menu.
		const int visible = bg.height * HLP_BG_W / HLP_BG_H;
		if( bg.width > visible )
		{
			bg.left = ( bg.width - visible ) / 2;
			bg.width = visible;
		}
		bg.sum = new uint32_t[HLP_BG_W * HLP_BG_H * 3]();
		okay = bg.sum != NULL;
	}
	for( int count = 0; okay; )
	{
		// Look one entry ahead: a tile whose right neighbor starts left of the
		// visible part is never read.
		bool more = false;
		if( pfile && ( pfile = EngFuncs::COM_ParseFile( pfile, token, sizeof( token ))))
		{
			Q_strncpy( tile[1].name, token, sizeof( tile[1].name ));
			if(( pfile = EngFuncs::COM_ParseFile( pfile, token, sizeof( token ))) && // "fit"
				( pfile = EngFuncs::COM_ParseFile( pfile, token, sizeof( token ))))
			{
				tile[1].x = atoi( token );
				if(( pfile = EngFuncs::COM_ParseFile( pfile, token, sizeof( token ))))
				{
					tile[1].y = atoi( token );
					more = true;
				}
			}
			if( !more )
				okay = false;
		}
		if( count && okay && tile[0].x < ( bg.left + bg.width ) * bg.skip &&
			!( more && tile[1].y == tile[0].y && tile[1].x > tile[0].x && tile[1].x <= bg.left * bg.skip ))
		{
			int size = 0;
			byte *tga = EngFuncs::COM_LoadFile( tile[0].name, &size );
			okay = tga && HLP_AddBackgroundTile( &bg, tga, size, tile[0].x, tile[0].y );
			if( tga )
				EngFuncs::COM_FreeFile( tga );
		}
		if( !more )
			break;
		tile[0] = tile[1];
		count++;
	}
	EngFuncs::COM_FreeFile( afile );

	const uint32_t area = (uint32_t)bg.width * bg.height;
	if( okay && bg.covered == area )
	{
		const int bytes = sizeof( header ) + HLP_BG_TEX_W * HLP_BG_TEX_H * 3;
		byte *tga = new byte[bytes]();
		if( tga )
		{
			memcpy( tga, header, sizeof( header ));
			const uint32_t *s = bg.sum;
			for( int y = 0; y < HLP_BG_H; y++ )
			{
				byte *d = tga + sizeof( header ) + y * HLP_BG_TEX_W * 3;
				for( int i = 0; i < HLP_BG_W * 3; i++ )
					*d++ = ( *s++ + area / 2 ) / area;
			}
			image = EngFuncs::PIC_Load( "#pocket_background.tga", tga, bytes, 0 );
			delete[] tga;
		}
	}
	delete[] bg.sum;
	if( !image )
		Con_Printf( "HLP_MENU: background %s unavailable\n", layout );
	return image;
}
