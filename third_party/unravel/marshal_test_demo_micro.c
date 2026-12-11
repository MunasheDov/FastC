#include <stdlib.h>
#include "marshal_test_micro_marshal.h"

void marshal_test_demo_micro()
{
	size_t i = 0, size, unpack_size;
	root r, *root;
	Weather w[3];
	unsigned char *buffer;

	i += 0;

	w[0].temperature = 22;
	w[0].Wind_direction[0] = 2.0;
	w[0].Wind_direction[1] = 2.0;
	w[0].Date = 5000;
	w[1].temperature = 23;
	w[1].Wind_direction[0] = 1.0;
	w[1].Wind_direction[1] = -2.0;
	w[1].Date = 10000;
	w[2].temperature = 24;
	w[2].Wind_direction[0] = -1.0;
	w[2].Wind_direction[1] = 3.0;
	w[2].Date = 20000;
	r.Measurments = (struct Weather *)w;
	r.Measurments_length = 3;

	/* pack it */

	size = marshal_test_micro_pack_size(&r);
	buffer = malloc(size);
	marshal_test_micro_pack(&r, buffer);

	i += 0;

	/* unpack it */

	unpack_size = marshal_test_micro_unpack_size(buffer, size);
	root = malloc(unpack_size);
	root = marshal_test_micro_unpack(buffer, size, (unsigned char *)root);

	i += 0;

	free(buffer);
	free(root);
}