
#include <string.h>
#include "forge.h"
#define MARSHAL_INTERNAL
#include "marshal.h"

#ifdef DEPRECATED

#define MARSHAL_ENUM_UNKNOWN_NAME "null"

size_t marshal_pack_enum_orderd_pack(uint8 *data, MarshalTypeID type, char *enum_name, uint member_count, char **names, boolean null_terminated)
{
	size_t size;
	uint i, j;
	char *n, *end;
	uint8 *d;
#ifdef MARSHAL_DEBUG
	if(member_count == 0)
	{
		printf("MARSHAL Error: An enum can not have zero members\n");
		return 0;
	}
	if(member_count > 256)
	{
		printf("MARSHAL Error: An enum can not have more than 256 members\n");
		return 0;
	}
#endif
	data[0] = MARSHAL_BT_ENUM_ORDERD;
	data[1] = (type - MARSHAL_TYPE_CUSTOM_ID_START) >> 2; 
	data[4] = member_count - 1; 
	
	d = &data[MARSHAL_ENUM_ORDERD_NAME_OFFSET];
	if(null_terminated)
	{
		n = enum_name;
		for(j = 0; *n != '\0' && j < MARSHAL_LIMIT_NAME_SIZE_MAX; j++)
			*d++ = *n++;
		*d++ = 0;
		for(i = 0; i < member_count; i++)
		{
			n = names[i];
			for(j = 0; *n != '\0' && j < MARSHAL_LIMIT_NAME_SIZE_MAX; j++)
				*d++ = *n++;
			*d++ = 0;
		}
	}else
	{
		n = enum_name;
		for(j = 0; ((*n >= 'A' && *n <= 'Z') || (*n >= 'a' && *n <= 'z') || (*n >= '0' && *n <= '9') || *n == '_') && j < MARSHAL_LIMIT_NAME_SIZE_MAX; j++)
			*d++ = *n++;
		*d++ = 0;
		
		for(i = 0; i < member_count; i++)
		{
			n = names[i];
			for(j = 0; ((*n >= 'A' && *n <= 'Z') || (*n >= 'a' && *n <= 'z') || (*n >= '0' && *n <= '9') || *n == '_') && j < MARSHAL_LIMIT_NAME_SIZE_MAX; j++)
				*d++ = *n++;
			*d++ = '\0';
		}
	}
	size = d - data;
#ifdef MARSHAL_DEBUG
	if(size > 0xFFFF)
	{
		printf("MARSHAL Error: The sum of all enums excede 0xFFFF\n");
		return 0;
	}
#endif
	data[2] = (uint8)(size & 0xFF); 
	data[3] = (uint8)((size >> 8) & 0xFF); 
	return size;
}

size_t marshal_pack_enum_orderd_pack_sizeof(char *enum_name, uint member_count, char **names, boolean null_terminated)
{
	size_t size, pos, add;
	uint i;
	char *n;
	uint8 *d;
	size = MARSHAL_ENUM_ORDERD_NAME_OFFSET;
#ifdef MARSHAL_DEBUG
	if(member_count == 0)
	{
		printf("MARSHAL Error: An enum can not have zero members\n");
		return 0;
	}
	if(member_count > 256)
	{
		printf("MARSHAL Error: An enum can not have more than 256 members\n");
		return 0;
	}
#endif
	if(null_terminated)
	{
		add = 1;
		for(n = enum_name; *n != '\0'; n++)
			add++;
		if(add >= MARSHAL_LIMIT_NAME_SIZE_MAX)
			add = MARSHAL_LIMIT_NAME_SIZE_MAX;
		size += add;
		for(i = 0; i < member_count; i++)
		{
			add = 1;
			for(n = names[i]; *n != '\0'; n++)
				add++;
			if(add >= MARSHAL_LIMIT_NAME_SIZE_MAX)
				add = MARSHAL_LIMIT_NAME_SIZE_MAX;
			size += add;
		}
	}else
	{
printf("name %u\n", size);
		add = 1;
		for(n = enum_name; (*n >= 'A' && *n <= 'Z') || (*n >= 'a' && *n <= 'z') || (*n >= '0' && *n <= '9') || *n == '_'; n++)
			add++;
		if(add >= MARSHAL_LIMIT_NAME_SIZE_MAX)
			add = MARSHAL_LIMIT_NAME_SIZE_MAX;
printf("name %u\n", add);
		size += add;
		for(i = 0; i < member_count; i++)
		{
			add = 1;
			for(n = names[i]; (*n >= 'A' && *n <= 'Z') || (*n >= 'a' && *n <= 'z') || (*n >= '0' && *n <= '9') || *n == '_'; n++)
				add++;
			if(add >= MARSHAL_LIMIT_NAME_SIZE_MAX)
				add = MARSHAL_LIMIT_NAME_SIZE_MAX;
			size += add;
printf("enum[%i] %u\n", i, add);
		}
	}

	

#ifdef MARSHAL_DEBUG
	if(size > 0xFFFF)
	{
		printf("MARSHAL Error: The sum of all enums excede 0xFFFF\n");
		return 0;
	}
#endif
	return size;
}

size_t marshal_pack_enum_orderd_unpack(uint8 *data, char **name, uint *member_count, char *enum_names[256])
{
	uint i, mc;
	uint8 *d;
	*member_count = (uint)data[4] + 1;
	mc = data[4];
	mc++;
	d = &data[5];
	if(name != NULL)
		*name = d;
	while(*d != '\0')
		d++;
	d++;
	if(enum_names == NULL)
		return MARSHAL_PACK_ENUM_SIZE_GET(data);
	
	for(i = 0; i < mc; i++)
	{
		enum_names[i] = d;
		while(*d != '\0')
			d++;
		d++;
	}
	return d - data;
}

char *marshal_pack_enum_enum_get(uint8 *data, uint8 id)
{
	uint i, mc;
	uint8 *d;
	if((uint)id > (uint)data[4] + 1)
		return MARSHAL_ENUM_UNKNOWN_NAME;
	d = &data[5];
	mc = id;
	while(*d != '\0')
		d++;
	d++;
	for(i = 0; i < mc; i++)
	{
		while(*d != '\0')
			d++;
		d++;
	}
	return d;
}

uint marshal_pack_enum_orderd_name_lookup(uint8 *data, char *name)
{
	uint i, mc;
	uint8 *d, *n;
	d = &data[5];
	mc = data[4];
	mc++;
	while(*d != '\0')
		d++;
	d++;
	for(i = 0; i < mc; i++)
	{
		for(n = (uint8 *)name; *n == *d; n++)
		{
			if(*d == '\0')
				return i;
			d++;
		}
		while(*d != '\0')
			d++;
		d++;
	}
	return ~0;
}


size_t marshal_pack_enum_orderd_validate(uint8 *data, size_t size, boolean silent)
{
	size_t expected_size;
	uint i, j, mc;
	uint8 *d, *end;
	if(size < 5)
	{
		if(!silent)
			printf("MARSHAL Error: Not enough memory to store header of enum.\n");
		return 0;
	}
	expected_size = MARSHAL_PACK_ENUM_SIZE_GET(data);
	if(size < expected_size)
	{
		if(!silent)
			printf("MARSHAL Error: Not enough memory to store reported sizeof enum.\n");
		return 0;
	}
	mc = ((uint)data[4]) + 1;
	d = &data[5];
	end = data + expected_size;
	for(j = MARSHAL_LIMIT_NAME_SIZE_MAX - 1; *d != '\0'; j--)
	{
		if(j == 0)
		{
			if(!silent)
				printf("MARSHAL Error: Enum name is longar than MARSHAL_LIMIT_NAME_SIZE_MAX.\n");
			return 0;
		}
		if(d == end)
		{
			if(!silent)
				printf("MARSHAL Error: Not enough memory to store name in enum.\n");
			return 0;
		}
		d++;
	}
	d++;
	for(i = 0; i < mc; i++)
	{
		for(j = MARSHAL_LIMIT_NAME_SIZE_MAX - 1; *d != '\0'; j--)
		{
			if(j == 0)
			{
				if(!silent)
					printf("MARSHAL Error: Enum member name is longar than MARSHAL_LIMIT_NAME_SIZE_MAX.\n");
				return 0;
			}
			if(d == end)
			{
				if(!silent)
					printf("MARSHAL Error: Not enough memory to store reported sizeof enum.\n");
				return 0;
			}
			d++;
		}
		if(d == end)
		{
			if(!silent)
				printf("MARSHAL Error: Not enough memory to store reported sizeof enum.\n");
			return 0;
		}
		d++;
	}
	if(d == end)
		return d - data;
	if(!silent)
		printf("MARSHAL Error: Memmory left after enumeratuion of enum names.\n");
	return 0;
}

void marshal_pack_enum_orderd_test()
{
	char *enum_names[4] = {"Hey", "Boy", "Hey", "Girl"}, *test;
	char *names[256], *name;
	uint8 buffer[256];
	size_t expected_size, size;
	uint member_count;
	uint output;
	expected_size = marshal_pack_enum_orderd_pack_sizeof("MyEnum", 4, enum_names, TRUE);

	size = marshal_pack_enum_orderd_pack(buffer, MARSHAL_TYPE_CUSTOM_ID_START + MARSHAL_TYPE_CUSTOM_ID_OFFSET_ENUM_ORDERD, "MyEnum", 4, enum_names, TRUE);
	if(size != expected_size)
		printf("MARSHAL Error: packed size and size_of size do not match.\n");

	marshal_pack_enum_orderd_validate(buffer, size, FALSE);
	

	output = marshal_pack_enum_orderd_name_lookup(buffer, enum_names[3]);

	test = marshal_pack_enum_enum_get(buffer, 0);
	test = marshal_pack_enum_enum_get(buffer, 1);
	test = marshal_pack_enum_enum_get(buffer, 3);
	test = marshal_pack_enum_enum_get(buffer, 8);
	size = marshal_pack_enum_orderd_unpack(buffer, &name, &member_count, names);
	member_count += 0;
}

#endif